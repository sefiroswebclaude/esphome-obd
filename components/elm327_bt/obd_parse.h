// Interpretación de respuestas del ELM327. Sin dependencias de ESPHome para poder probarlo en el PC.
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>

typedef std::vector<uint8_t> Bytes;

inline int hexv(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

// Separa en líneas y quita espacios. Descarta el texto que no sea hexadecimal (SEARCHING..., NO DATA...).
inline std::vector<std::string> hexLines(const std::string &raw) {
  std::vector<std::string> out;
  std::string cur;
  for (size_t i = 0; i <= raw.size(); i++) {
    char c = i < raw.size() ? raw[i] : '\n';
    if (c == '\r' || c == '\n' || c == '>') {
      size_t dots = cur.rfind("...");  // "SEARCHING...4100BE1F" llega a veces en una sola línea
      if (dots != std::string::npos) cur = cur.substr(dots + 3);
      bool ok = !cur.empty();
      for (char k : cur) if (hexv(k) < 0 && k != ':') ok = false;
      if (ok) out.push_back(cur);
      cur.clear();
    } else if (c != ' ' && c != '\0') cur += c;
  }
  return out;
}

inline Bytes toBytes(const std::string &h) {
  Bytes b;
  for (size_t i = 0; i + 1 < h.size(); i += 2) b.push_back(hexv(h[i]) << 4 | hexv(h[i + 1]));
  return b;
}

// Respuestas al modo 01 para un PID: una por cada centralita que conteste, ya sin la cabecera "41 PID".
inline std::vector<Bytes> pidReplies(const std::string &raw, uint8_t pid) {
  char pre[5];
  snprintf(pre, sizeof pre, "41%02X", pid);
  std::vector<Bytes> r;
  for (auto &l : hexLines(raw))
    if (l.compare(0, 4, pre) == 0 && l.size() > 4) r.push_back(toBytes(l.substr(4)));
  return r;
}

inline std::string dtcName(uint8_t a, uint8_t b) {
  char s[8];
  snprintf(s, sizeof s, "%c%d%X%02X", "PCBU"[a >> 6], (a >> 4) & 3, a & 15, b);
  return s;
}

// Códigos de avería (modo 03 -> 0x43, modo 07 -> 0x47).
inline std::vector<std::string> dtcs(const std::string &raw, uint8_t head, bool can) {
  std::vector<std::string> out;
  std::vector<Bytes> msgs;
  std::string multi;
  size_t total = 0;
  for (auto &l : hexLines(raw)) {
    size_t p = l.find(':');
    if (p != std::string::npos) multi += l.substr(p + 1);
    else if (can && l.size() == 3) total = hexv(l[0]) * 256 + hexv(l[1]) * 16 + hexv(l[2]);
    else msgs.push_back(toBytes(l));
  }
  if (!multi.empty()) {
    Bytes b = toBytes(multi);
    if (total && b.size() > total) b.resize(total);
    msgs.push_back(b);
  }
  for (auto &m : msgs) {
    if (m.empty() || m[0] != head) continue;
    for (size_t i = can ? 2 : 1; i + 1 < m.size(); i += 2)
      if (m[i] || m[i + 1]) out.push_back(dtcName(m[i], m[i + 1]));
  }
  return out;
}

// Número de bastidor (modo 09, PID 02). En CAN llega en tramas "0:", "1:"...; en línea K, en 5 líneas de 4 bytes.
inline std::string parseVin(const std::string &raw) {
  std::string multi, vin;
  Bytes all;
  for (auto &l : hexLines(raw)) {
    size_t p = l.find(':');
    if (p != std::string::npos) multi += l.substr(p + 1);
    else if (l.compare(0, 4, "4902") == 0 && l.size() > 6)
      for (uint8_t b : toBytes(l.substr(6))) all.push_back(b);
  }
  if (multi.compare(0, 4, "4902") == 0 && multi.size() > 6) all = toBytes(multi.substr(6));
  for (uint8_t b : all)
    if ((b >= '0' && b <= '9') || (b >= 'A' && b <= 'Z')) vin += (char) b;
  if (vin.size() > 17) vin.resize(17);
  return vin.size() == 17 ? vin : "";
}

struct PidInfo { uint8_t pid; uint8_t len; const char *name; };
static const PidInfo PIDS[] = {
  {0x01, 4, "Estado de averias"}, {0x03, 2, "Estado del sistema de combustible"},
  {0x04, 1, "Carga del motor"}, {0x05, 1, "Temperatura del refrigerante"},
  {0x06, 1, "Ajuste combustible corto B1"}, {0x07, 1, "Ajuste combustible largo B1"},
  {0x08, 1, "Ajuste combustible corto B2"}, {0x09, 1, "Ajuste combustible largo B2"},
  {0x0A, 1, "Presion de combustible"}, {0x0B, 1, "MAP (presion del colector)"},
  {0x0C, 2, "Revoluciones"}, {0x0D, 1, "Velocidad"}, {0x0E, 1, "Avance del encendido"},
  {0x0F, 1, "Temperatura aire de admision"}, {0x10, 2, "MAF (caudal de aire)"},
  {0x11, 1, "Posicion del acelerador"}, {0x13, 1, "Sondas lambda presentes"},
  {0x14, 2, "Sonda lambda B1S1"}, {0x15, 2, "Sonda lambda B1S2"}, {0x1C, 1, "Norma OBD"},
  {0x1F, 2, "Tiempo desde el arranque"}, {0x21, 2, "Km con testigo de averia encendido"},
  {0x23, 2, "Presion del rail"}, {0x2C, 1, "EGR ordenada"}, {0x2D, 1, "Error de EGR"},
  {0x2E, 1, "Purga de vapores"}, {0x2F, 1, "NIVEL DE COMBUSTIBLE"},
  {0x30, 1, "Calentamientos desde borrado"}, {0x31, 2, "KM DESDE BORRADO DE CODIGOS"},
  {0x33, 1, "Presion atmosferica"}, {0x42, 2, "Voltaje de la centralita"},
  {0x43, 2, "Carga absoluta"}, {0x45, 1, "Acelerador relativo"}, {0x46, 1, "Temperatura exterior"},
  {0x47, 1, "Acelerador B"}, {0x49, 1, "Pedal D"}, {0x4A, 1, "Pedal E"}, {0x4C, 1, "Acelerador ordenado"},
  {0x51, 1, "Tipo de combustible"}, {0x5C, 1, "Temperatura del aceite"},
  {0x5E, 2, "Consumo (l/h)"}, {0xA6, 4, "CUENTAKILOMETROS"},
};

inline const PidInfo *pidInfo(uint8_t pid) {
  for (auto &p : PIDS) if (p.pid == pid) return &p;
  return nullptr;
}

inline std::string decodePid(uint8_t pid, const Bytes &d) {
  const PidInfo *p = pidInfo(pid);
  if (!p || d.size() < p->len) return "";
  int A = d[0], B = d.size() > 1 ? d[1] : 0;
  int W = A * 256 + B;
  char s[64] = "";
  switch (pid) {
    case 0x01: snprintf(s, sizeof s, "testigo %s, %d averias", A & 128 ? "ENCENDIDO" : "apagado", A & 127); break;
    case 0x04: case 0x11: case 0x2C: case 0x2E: case 0x2F: case 0x45: case 0x47: case 0x49: case 0x4A: case 0x4C:
      snprintf(s, sizeof s, "%.1f %%", A * 100.0 / 255); break;
    case 0x05: case 0x0F: case 0x46: case 0x5C: snprintf(s, sizeof s, "%d C", A - 40); break;
    case 0x06: case 0x07: case 0x08: case 0x09: case 0x2D:
      snprintf(s, sizeof s, "%.1f %%", A * 100.0 / 128 - 100); break;
    case 0x0A: snprintf(s, sizeof s, "%d kPa", A * 3); break;
    case 0x0B: case 0x33: snprintf(s, sizeof s, "%d kPa", A); break;
    case 0x0C: snprintf(s, sizeof s, "%.0f rpm", W / 4.0); break;
    case 0x0D: snprintf(s, sizeof s, "%d km/h", A); break;
    case 0x0E: snprintf(s, sizeof s, "%.1f grados", A / 2.0 - 64); break;
    case 0x10: snprintf(s, sizeof s, "%.2f g/s", W / 100.0); break;
    case 0x14: case 0x15: snprintf(s, sizeof s, "%.3f V", A / 200.0); break;
    case 0x1F: snprintf(s, sizeof s, "%d s", W); break;
    case 0x21: case 0x31: snprintf(s, sizeof s, "%d km", W); break;
    case 0x23: snprintf(s, sizeof s, "%ld kPa", (long)W * 10); break;
    case 0x30: case 0x1C: case 0x51: snprintf(s, sizeof s, "%d", A); break;
    case 0x42: snprintf(s, sizeof s, "%.2f V", W / 1000.0); break;
    case 0x43: snprintf(s, sizeof s, "%.1f %%", W * 100.0 / 255); break;
    case 0x5E: snprintf(s, sizeof s, "%.2f l/h", W / 20.0); break;
    case 0xA6: snprintf(s, sizeof s, "%.1f km",
      ((uint32_t)d[0] << 24 | (uint32_t)d[1] << 16 | (uint32_t)d[2] << 8 | d[3]) / 10.0); break;
  }
  return s;
}

// Valor numérico de los PID que se publican como sensores. NAN si no se sabe interpretar.
inline float pidValue(uint8_t pid, const Bytes &d) {
  const PidInfo *p = pidInfo(pid);
  if (!p || d.size() < p->len) return NAN;
  int A = d[0], W = d.size() > 1 ? A * 256 + d[1] : 0;
  switch (pid) {
    case 0x04: case 0x2F: return A * 100.0f / 255;
    case 0x05: case 0x0F: return A - 40;
    case 0x0B: case 0x0D: return A;
    case 0x0C: return W / 4.0f;
    case 0x10: return W / 100.0f;
    case 0x31: return W;
    default: return NAN;
  }
}

#include "elm327_bt.h"
#ifdef USE_ESP32

#include <algorithm>
#include <cinttypes>
#include <cstring>

#include <esp_bt.h>
#include <esp_bt_device.h>
#include <esp_bt_main.h>
#include <driver/gpio.h>
#include <nvs.h>

#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "obd_parse.h"
#ifdef USE_API
#include "esphome/components/api/api_server.h"
#endif

namespace esphome {
namespace elm327_bt {

static const char *const TAG = "elm327_bt";

static const EventBits_t EV_SPP_READY = 1 << 0;
static const EventBits_t EV_DISC_DONE = 1 << 1;
static const EventBits_t EV_NAME_DONE = 1 << 2;
static const EventBits_t EV_SDP_OK = 1 << 3;
static const EventBits_t EV_FAIL = 1 << 4;
static const EventBits_t EV_OPEN = 1 << 5;

static const uint32_t RETRY_MS = 20000;
static const uint32_t ECU_RETRY_MS = 30000;
static const size_t MAX_LINES = 400;
static const uint32_t LINE_GAP_MS = 25;  // sin prisa: el envío por WiFi descarta líneas si se satura

// Informes en la flash: r0..r2 en rueda, y "next" con el total escrito.
static const char *const NVS_SPACE = "elm327_bt";
static const uint32_t REPORT_SLOTS = 3;

static Elm327Bt *instance = nullptr;  // las devoluciones de llamada del IDF no llevan contexto

static uint64_t to_u64(const uint8_t *a) {
  uint64_t m = 0;
  for (int i = 0; i < 6; i++)
    m = m << 8 | a[i];
  return m;
}
static void to_bda(uint64_t m, esp_bd_addr_t a) {
  for (int i = 5; i >= 0; i--, m >>= 8)
    a[i] = m & 0xFF;
}
static std::string mac_str(uint64_t m) {
  esp_bd_addr_t a;
  to_bda(m, a);
  char s[18];
  snprintf(s, sizeof(s), "%02X:%02X:%02X:%02X:%02X:%02X", a[0], a[1], a[2], a[3], a[4], a[5]);
  return s;
}
static std::string upper(std::string s) {
  for (auto &c : s)
    if (c >= 'a' && c <= 'z')
      c -= 32;
  return s;
}
static std::string one_line(const std::string &r) {
  std::string o;
  for (char c : r) {
    if (c == '\r' || c == '\n') {
      if (!o.empty() && o.back() != '/')
        o += '/';
    } else if (c >= 32 && c < 127) {
      o += c;
    }
  }
  while (!o.empty() && (o.back() == '/' || o.back() == ' '))
    o.pop_back();
  return o;
}

// ---------- Bucle principal de ESPHome ----------

void Elm327Bt::setup() {
  instance = this;
  if (this->led_pin_ >= 0) {
    gpio_reset_pin((gpio_num_t) this->led_pin_);
    gpio_set_direction((gpio_num_t) this->led_pin_, GPIO_MODE_OUTPUT);
  }
  this->pref_ = global_preferences->make_preference<uint64_t>(fnv1_hash("elm327_bt_mac"), true);
  if (!this->fixed_mac_) {
    uint64_t saved = 0;
    if (this->pref_.load(&saved))
      this->mac_ = saved;
  }
  this->events_ = xEventGroupCreate();
  this->rx_ = xStreamBufferCreate(1024, 1);
  if (this->events_ == nullptr || this->rx_ == nullptr || !this->start_bluetooth_()) {
    this->mark_failed();
    return;
  }
  if (xTaskCreate(Elm327Bt::task_entry, "elm327", 8192, this, 1, nullptr) != pdPASS)
    this->mark_failed();
}

bool Elm327Bt::start_bluetooth_() {
  esp_bt_controller_mem_release(ESP_BT_MODE_BLE);
  esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
  cfg.mode = ESP_BT_MODE_CLASSIC_BT;
  esp_bluedroid_config_t host = BT_BLUEDROID_INIT_CONFIG_DEFAULT();
  esp_spp_cfg_t spp{};
  spp.mode = ESP_SPP_MODE_CB;
  spp.enable_l2cap_ertm = true;

  esp_err_t err = esp_bt_controller_init(&cfg);
  if (err == ESP_OK)
    err = esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT);
  if (err == ESP_OK)
    err = esp_bluedroid_init_with_cfg(&host);
  if (err == ESP_OK)
    err = esp_bluedroid_enable();
  if (err == ESP_OK)
    err = esp_bt_gap_register_callback(Elm327Bt::gap_cb);
  if (err == ESP_OK)
    err = esp_spp_register_callback(Elm327Bt::spp_cb);
  if (err == ESP_OK)
    err = esp_spp_enhanced_init(&spp);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "No arranca el Bluetooth: %s", esp_err_to_name(err));
    return false;
  }
  // Emparejado seguro sin pantalla ni teclado; los lectores antiguos piden PIN fijo.
  esp_bt_io_cap_t io = ESP_BT_IO_CAP_NONE;
  esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &io, sizeof(io));
  esp_bt_pin_code_t pin{};
  memcpy(pin, this->pin_code_.data(), this->pin_code_.size());
  esp_bt_gap_set_pin(ESP_BT_PIN_TYPE_FIXED, this->pin_code_.size(), pin);
  esp_bt_gap_set_scan_mode(ESP_BT_NON_CONNECTABLE, ESP_BT_NON_DISCOVERABLE);
  return true;
}

void Elm327Bt::update_led_() {
  if (this->led_pin_ < 0)
    return;
  uint32_t now = millis();
  // Fijo: informe guardado. Rápido: leyendo el coche. Lento: buscando el lector o esperando el contacto.
  bool on = this->scanning_ ? (now / 100) % 2 : (this->saved_ ? true : (now / 1000) % 2);
  gpio_set_level((gpio_num_t) this->led_pin_, on);
}

void Elm327Bt::loop() {
  this->update_led_();
#ifdef USE_API
  // Al abrir los registros por WiFi se enseñan los informes guardados.
  bool client = api::global_api_server != nullptr && api::global_api_server->is_connected();
  if (client && !this->client_seen_)
    this->set_timeout("informes", 3000, [this]() { this->print_report(); });
  this->client_seen_ = client;
#endif
  std::string line;
  bool has_line = false;
  uint64_t save = 0;
  // Se copia bajo el cerrojo y se publica fuera para no frenar a la tarea.
  std::vector<std::pair<sensor::Sensor *, float>> numbers;
  std::vector<std::pair<text_sensor::TextSensor *, std::string>> texts;
  {
    LockGuard guard(this->lock_);
    if (!this->lines_.empty() && millis() - this->last_line_ >= LINE_GAP_MS) {
      this->last_line_ = millis();
      line = std::move(this->lines_.front());
      this->lines_.pop_front();
      has_line = true;
    }
    std::swap(save, this->mac_to_save_);
    auto num = [&](NumberOut &o) {
      if (o.dirty && o.sensor != nullptr)
        numbers.emplace_back(o.sensor, o.value);
      o.dirty = false;
    };
    num(this->voltage_);
    for (auto &p : this->pids_)
      num(p);
    for (TextOut *t : {&this->status_, &this->protocol_, &this->trouble_}) {
      if (t->dirty && t->sensor != nullptr)
        texts.emplace_back(t->sensor, t->value);
      t->dirty = false;
    }
  }
  if (has_line)
    ESP_LOGI(TAG, "%s", line.c_str());
  if (save != 0 && !this->fixed_mac_)
    this->pref_.save(&save);
  for (auto &n : numbers)
    n.first->publish_state(n.second);
  for (auto &t : texts)
    t.first->publish_state(t.second);
}

void Elm327Bt::dump_config() {
  ESP_LOGCONFIG(TAG, "ELM327 por Bluetooth clásico:");
  ESP_LOGCONFIG(TAG, "  Nombre buscado: %s", this->name_filter_.c_str());
  if (this->fixed_mac_)
    ESP_LOGCONFIG(TAG, "  MAC fija: %s", mac_str(this->mac_).c_str());
  LOG_UPDATE_INTERVAL(this);
}

void Elm327Bt::print_report() {
  std::vector<std::string> out;
  nvs_handle_t h;
  uint32_t next = 0;
  if (nvs_open(NVS_SPACE, NVS_READONLY, &h) == ESP_OK) {
    nvs_get_u32(h, "next", &next);
    uint32_t count = std::min(next, REPORT_SLOTS);
    for (uint32_t i = next - count; i < next; i++) {
      char key[8];
      snprintf(key, sizeof(key), "r%" PRIu32, i % REPORT_SLOTS);
      size_t len = 0;
      if (nvs_get_blob(h, key, nullptr, &len) != ESP_OK || len == 0)
        continue;
      std::string text(len, '\0');
      if (nvs_get_blob(h, key, &text[0], &len) != ESP_OK)
        continue;
      char title[64];
      snprintf(title, sizeof(title), "##### Informe guardado n.º %" PRIu32 "%s #####", i + 1,
               i + 1 == next ? " (el último)" : "");
      out.push_back(title);
      size_t pos = 0;
      while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos)
          nl = text.size();
        out.push_back(text.substr(pos, nl - pos));
        pos = nl + 1;
      }
    }
    nvs_close(h);
  }
  if (out.empty())
    out.push_back("Todavía no hay ningún informe guardado.");
  LockGuard guard(this->lock_);
  for (auto &l : out)
    if (this->lines_.size() < MAX_LINES)
      this->lines_.push_back(l);
}

bool Elm327Bt::save_report_(const std::string &text) {
  nvs_handle_t h;
  if (nvs_open(NVS_SPACE, NVS_READWRITE, &h) != ESP_OK)
    return false;
  uint32_t next = 0;
  nvs_get_u32(h, "next", &next);
  char key[8];
  snprintf(key, sizeof(key), "r%" PRIu32, next % REPORT_SLOTS);
  esp_err_t err = nvs_set_blob(h, key, text.data(), text.size());
  if (err == ESP_OK)
    err = nvs_set_u32(h, "next", next + 1);
  if (err == ESP_OK)
    err = nvs_commit(h);
  nvs_close(h);
  return err == ESP_OK;
}

// ---------- Devoluciones de llamada (tarea del Bluetooth) ----------

void Elm327Bt::gap_cb(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param) {
  Elm327Bt *self = instance;
  switch (event) {
    case ESP_BT_GAP_DISC_RES_EVT: {
      uint64_t mac = to_u64(param->disc_res.bda);
      std::string name;
      for (int i = 0; i < param->disc_res.num_prop; i++) {
        auto &p = param->disc_res.prop[i];
        if (p.type == ESP_BT_GAP_DEV_PROP_BDNAME) {
          name.assign((const char *) p.val, strnlen((const char *) p.val, p.len));
        } else if (p.type == ESP_BT_GAP_DEV_PROP_EIR && name.empty()) {
          uint8_t len = 0;
          uint8_t *n = esp_bt_gap_resolve_eir_data((uint8_t *) p.val, ESP_BT_EIR_TYPE_CMPL_LOCAL_NAME, &len);
          if (n == nullptr)
            n = esp_bt_gap_resolve_eir_data((uint8_t *) p.val, ESP_BT_EIR_TYPE_SHORT_LOCAL_NAME, &len);
          if (n != nullptr)
            name.assign((const char *) n, len);
        }
      }
      LockGuard guard(self->lock_);
      for (auto &f : self->found_) {
        if (f.mac == mac) {
          if (f.name.empty())
            f.name = name;
          return;
        }
      }
      if (self->found_.size() < 20)
        self->found_.push_back({mac, name});
      break;
    }
    case ESP_BT_GAP_DISC_STATE_CHANGED_EVT:
      if (param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STOPPED)
        xEventGroupSetBits(self->events_, EV_DISC_DONE);
      break;
    case ESP_BT_GAP_READ_REMOTE_NAME_EVT: {
      {
        LockGuard guard(self->lock_);
        self->remote_name_.clear();
        if (param->read_rmt_name.stat == ESP_BT_STATUS_SUCCESS)
          self->remote_name_ = (const char *) param->read_rmt_name.rmt_name;
      }
      xEventGroupSetBits(self->events_, EV_NAME_DONE);
      break;
    }
    case ESP_BT_GAP_PIN_REQ_EVT: {
      esp_bt_pin_code_t pin{};
      memcpy(pin, self->pin_code_.data(), self->pin_code_.size());
      esp_bt_gap_pin_reply(param->pin_req.bda, true, self->pin_code_.size(), pin);
      break;
    }
    case ESP_BT_GAP_CFM_REQ_EVT:
      esp_bt_gap_ssp_confirm_reply(param->cfm_req.bda, true);
      break;
    default:
      break;
  }
}

void Elm327Bt::spp_cb(esp_spp_cb_event_t event, esp_spp_cb_param_t *param) {
  Elm327Bt *self = instance;
  switch (event) {
    case ESP_SPP_INIT_EVT:
      if (param->init.status == ESP_SPP_SUCCESS)
        xEventGroupSetBits(self->events_, EV_SPP_READY);
      break;
    case ESP_SPP_DISCOVERY_COMP_EVT:
      if (param->disc_comp.status == ESP_SPP_SUCCESS && param->disc_comp.scn_num > 0) {
        self->scn_ = param->disc_comp.scn[0];
        xEventGroupSetBits(self->events_, EV_SDP_OK);
      } else {
        xEventGroupSetBits(self->events_, EV_FAIL);
      }
      break;
    case ESP_SPP_OPEN_EVT:
      if (param->open.status == ESP_SPP_SUCCESS) {
        self->handle_ = param->open.handle;
        self->connected_ = true;
        xEventGroupSetBits(self->events_, EV_OPEN);
      } else {
        xEventGroupSetBits(self->events_, EV_FAIL);
      }
      break;
    case ESP_SPP_CLOSE_EVT:
      self->connected_ = false;
      xEventGroupSetBits(self->events_, EV_FAIL);
      break;
    case ESP_SPP_DATA_IND_EVT:
      if (param->data_ind.status == ESP_SPP_SUCCESS)
        xStreamBufferSend(self->rx_, param->data_ind.data, param->data_ind.len, 0);
      break;
    default:
      break;
  }
}

// ---------- Tarea del ELM327 ----------

void Elm327Bt::say_(const std::string &line) {
  LockGuard guard(this->lock_);
  if (this->lines_.size() < MAX_LINES)
    this->lines_.push_back(line);
}
void Elm327Bt::set_text_(TextOut &out, const std::string &value) {
  LockGuard guard(this->lock_);
  if (out.value == value)
    return;
  out.value = value;
  out.dirty = true;
}
void Elm327Bt::set_number_(NumberOut &out, float value) {
  LockGuard guard(this->lock_);
  if (std::isnan(value) && std::isnan(out.value))
    return;
  out.value = value;
  out.dirty = true;
}
void Elm327Bt::invalidate_() {
  for (auto &p : this->pids_)
    this->set_number_(p, NAN);
}

void Elm327Bt::run_() {
  xEventGroupWaitBits(this->events_, EV_SPP_READY, pdFALSE, pdFALSE, portMAX_DELAY);
  for (;;) {
    if (this->connect_()) {
      this->serve_();
      this->say_("Conexión con el ELM327 cerrada.");
    }
    this->close_();
    this->invalidate_();
    this->set_number_(this->voltage_, NAN);
    this->set_text_(this->status_, "Desconectado");
    vTaskDelay(pdMS_TO_TICKS(RETRY_MS));
  }
}

void Elm327Bt::close_() {
  if (this->connected_) {
    esp_spp_disconnect(this->handle_);
    for (int i = 0; i < 30 && this->connected_; i++)
      vTaskDelay(pdMS_TO_TICKS(100));
  }
}

bool Elm327Bt::open_(uint64_t mac) {
  this->say_("Conectando con " + mac_str(mac));
  esp_bd_addr_t bda;
  to_bda(mac, bda);
  // Con autenticación primero; algunos clones solo aceptan sin ella.
  for (esp_spp_sec_t sec : {ESP_SPP_SEC_AUTHENTICATE, ESP_SPP_SEC_NONE}) {
    xEventGroupClearBits(this->events_, EV_SDP_OK | EV_FAIL | EV_OPEN);
    if (esp_spp_start_discovery(bda) != ESP_OK)
      return false;
    EventBits_t ev = xEventGroupWaitBits(this->events_, EV_SDP_OK | EV_FAIL, pdFALSE, pdFALSE, pdMS_TO_TICKS(15000));
    if (!(ev & EV_SDP_OK))
      return false;
    xStreamBufferReset(this->rx_);
    xEventGroupClearBits(this->events_, EV_FAIL);
    if (esp_spp_connect(sec, ESP_SPP_ROLE_MASTER, this->scn_, bda) != ESP_OK)
      return false;
    ev = xEventGroupWaitBits(this->events_, EV_OPEN | EV_FAIL, pdFALSE, pdFALSE, pdMS_TO_TICKS(20000));
    if ((ev & EV_OPEN) && this->connected_)
      return true;
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
  return false;
}

uint64_t Elm327Bt::discover_() {
  this->say_("Buscando un Bluetooth que contenga \"" + this->name_filter_ + "\" (13 s)...");
  {
    LockGuard guard(this->lock_);
    this->found_.clear();
  }
  xEventGroupClearBits(this->events_, EV_DISC_DONE);
  if (esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, 10, 0) != ESP_OK)
    return 0;
  if (!(xEventGroupWaitBits(this->events_, EV_DISC_DONE, pdFALSE, pdFALSE, pdMS_TO_TICKS(20000)) & EV_DISC_DONE))
    esp_bt_gap_cancel_discovery();

  std::vector<Found> list;
  {
    LockGuard guard(this->lock_);
    list = this->found_;
  }
  uint64_t match = 0;
  for (auto &f : list) {
    // Los lectores antiguos no anuncian el nombre: hay que preguntárselo.
    if (f.name.empty()) {
      esp_bd_addr_t bda;
      to_bda(f.mac, bda);
      xEventGroupClearBits(this->events_, EV_NAME_DONE);
      if (esp_bt_gap_read_remote_name(bda) == ESP_OK &&
          (xEventGroupWaitBits(this->events_, EV_NAME_DONE, pdFALSE, pdFALSE, pdMS_TO_TICKS(8000)) & EV_NAME_DONE)) {
        LockGuard guard(this->lock_);
        f.name = this->remote_name_;
      }
    }
    this->say_("  visto: " + mac_str(f.mac) + "  " + (f.name.empty() ? "(sin nombre)" : f.name));
    if (match == 0 && upper(f.name).find(upper(this->name_filter_)) != std::string::npos)
      match = f.mac;
  }
  if (match == 0)
    this->say_("No aparece el lector. ¿Está enchufado, y el móvil y el PC desconectados de él?");
  return match;
}

bool Elm327Bt::connect_() {
  this->set_text_(this->status_, "Buscando");
  bool ok = this->mac_ != 0 && this->open_(this->mac_);
  if (!ok && !this->fixed_mac_) {
    uint64_t mac = this->discover_();
    if (mac == 0)
      return false;
    ok = this->open_(mac);
    if (ok) {
      this->mac_ = mac;
      LockGuard guard(this->lock_);
      this->mac_to_save_ = mac;
    }
  }
  if (!ok) {
    this->say_("No conecta con el lector.");
    return false;
  }
  this->cmd_("ATZ", 3000);
  vTaskDelay(pdMS_TO_TICKS(300));
  for (const char *c : {"ATE0", "ATL0", "ATH0", "ATSP0"})
    this->cmd_(c, 1500);
  this->say_("Conectado al ELM327: " + one_line(this->cmd_("ATI", 1500)));
  this->set_text_(this->status_, "Conectado, esperando al coche");
  this->ecu_awake_ = false;
  this->scanned_ = false;  // el lector puede haber cambiado de coche
  this->last_ecu_try_ = 0;
  return this->connected_;
}

std::string Elm327Bt::cmd_(const char *cmd, uint32_t timeout_ms) {
  std::string r;
  if (!this->connected_)
    return r;
  xStreamBufferReset(this->rx_);
  std::string out = std::string(cmd) + "\r";
  if (esp_spp_write(this->handle_, out.size(), (uint8_t *) out.data()) != ESP_OK)
    return r;
  uint32_t t0 = millis();
  char buf[64];
  while (millis() - t0 < timeout_ms && this->connected_) {
    size_t n = xStreamBufferReceive(this->rx_, buf, sizeof(buf), pdMS_TO_TICKS(50));
    for (size_t i = 0; i < n; i++) {
      if (buf[i] == '>')
        return r;
      if (r.size() < 1500)
        r += buf[i];
    }
  }
  return r;
}

void Elm327Bt::serve_() {
  uint8_t silent = 0;
  while (this->connected_) {
    if (this->scan_now_.exchange(false)) {
      this->scanned_ = false;
      this->last_ecu_try_ = 0;
    }
    if (this->poll_now_.exchange(false)) {
      std::string v = one_line(this->cmd_("ATRV", 2000));
      // Sin respuesta tres veces seguidas: el enlace está muerto aunque la pila no lo diga.
      silent = v.empty() ? silent + 1 : 0;
      if (silent >= 3)
        return;
      auto volts = parse_number<float>(v.substr(0, v.find_first_not_of("0123456789.")));
      this->set_number_(this->voltage_, volts.has_value() ? *volts : NAN);
      if (this->ecu_awake_)
        this->poll_();
    }
    bool due = this->last_ecu_try_ == 0 || millis() - this->last_ecu_try_ > ECU_RETRY_MS;
    if ((!this->ecu_awake_ || !this->scanned_) && due) {
      this->scanning_ = !this->scanned_;
      bool ok = this->scan_();
      this->scanning_ = false;
      if (ok) {
        this->scanned_ = true;
        this->ecu_awake_ = true;
        this->set_text_(this->status_, "Leyendo el coche");
        this->poll_();
      } else {
        this->ecu_awake_ = false;
        this->set_text_(this->status_, "Conectado, sin contacto");
      }
      this->last_ecu_try_ = millis() | 1;
    }
    vTaskDelay(pdMS_TO_TICKS(100));
  }
}

void Elm327Bt::poll_() {
  bool any_expected = false, any = false;
  for (auto &p : this->pids_) {
    bool sup = false;
    for (uint8_t s : this->supported_)
      sup |= s == p.pid;
    if (!sup)
      continue;
    any_expected = true;
    char c[8];
    snprintf(c, sizeof(c), "01%02X", p.pid);
    auto rep = pidReplies(this->cmd_(c, 3000), p.pid);
    float v = rep.empty() ? NAN : pidValue(p.pid, rep[0]);
    any |= !std::isnan(v);
    this->set_number_(p, v);
    if (rep.empty() && !any)
      break;  // la centralita se ha dormido: no esperar por el resto
  }
  if (any_expected && !any) {
    this->ecu_awake_ = false;
    this->last_ecu_try_ = millis() | 1;
    this->invalidate_();
    this->set_text_(this->status_, "Conectado, sin contacto");
  }
}

bool Elm327Bt::scan_() {
  std::string r = this->cmd_("0100", 25000);
  if (pidReplies(r, 0x00).empty())
    return false;
  if (this->scanned_)
    return true;  // ya se conoce el coche: bastaba con saber que contesta

  std::vector<std::string> rep;
  this->say_("El coche contesta. Escaneando...");
  rep.push_back("=== INFORME OBD ===");
  rep.push_back("Batería: " + one_line(this->cmd_("ATRV", 1500)));
  std::string proto = one_line(this->cmd_("ATDP", 1500));
  std::string pn = one_line(this->cmd_("ATDPN", 1500));
  bool can = !pn.empty() && hexv(pn.back()) >= 6;
  rep.push_back("Protocolo: " + proto + " (" + pn + ")");
  this->set_text_(this->protocol_, proto);
  std::string vin_raw = this->cmd_("0902", 8000);
  std::string vin = parseVin(vin_raw);
  rep.push_back("Bastidor: " + (vin.empty() ? "no lo da" : vin) + "  [" + one_line(vin_raw) + "]");

  std::vector<uint8_t> sup;
  for (int base = 0; base <= 0xC0; base += 0x20) {
    if (base != 0) {
      char c[8];
      snprintf(c, sizeof(c), "01%02X", base);
      r = this->cmd_(c, 5000);
    }
    uint32_t mask = 0;
    for (auto &b : pidReplies(r, base))
      if (b.size() >= 4)
        mask |= (uint32_t) b[0] << 24 | (uint32_t) b[1] << 16 | (uint32_t) b[2] << 8 | b[3];
    char id[16];
    snprintf(id, sizeof(id), "Mapa %02X: ", base);
    rep.push_back(id + one_line(r));
    for (int i = 1; i < 32; i++)
      if (mask >> (32 - i) & 1)
        sup.push_back(base + i);
    if (!(mask & 1))
      break;
  }
  auto has = [&](uint8_t p) {
    for (uint8_t x : sup)
      if (x == p)
        return "SÍ";
    return "NO";
  };
  rep.push_back("--- RESUMEN ---");
  rep.push_back(std::string("Cuentakilómetros (A6): ") + has(0xA6));
  rep.push_back(std::string("Km desde borrado (31): ") + has(0x31));
  rep.push_back(std::string("Nivel de combustible (2F): ") + has(0x2F));
  rep.push_back(std::string("MAF (10): ") + has(0x10));
  rep.push_back(std::string("MAP (0B): ") + has(0x0B));
  rep.push_back(std::string("Consumo directo (5E): ") + has(0x5E));

  rep.push_back("--- DATOS ---");
  for (uint8_t p : sup) {
    char c[8];
    snprintf(c, sizeof(c), "01%02X", p);
    r = this->cmd_(c, 5000);
    if (!this->connected_)
      return false;
    auto d = pidReplies(r, p);
    const PidInfo *inf = pidInfo(p);
    std::string line = std::string(c + 2) + " " + (inf != nullptr ? inf->name : "(otro)") + ": ";
    if (!d.empty())
      line += decodePid(p, d[0]);
    rep.push_back(line + "  [" + one_line(r) + "]");
  }

  rep.push_back("--- AVERÍAS ---");
  std::string codes;
  for (int i = 0; i < 2; i++) {
    r = this->cmd_(i == 0 ? "03" : "07", 8000);
    std::string l;
    for (auto &d : dtcs(r, i == 0 ? 0x43 : 0x47, can))
      l += (l.empty() ? "" : " ") + d;
    if (i == 0)
      codes = l;
    rep.push_back(std::string(i == 0 ? "Guardadas: " : "Pendientes: ") + (l.empty() ? "ninguna" : l) + "  [" +
                  one_line(r) + "]");
  }
  rep.push_back("=== FIN DEL INFORME ===");
  if (!this->connected_)
    return false;
  this->set_text_(this->trouble_, codes.empty() ? "Ninguna" : codes);
  this->supported_ = sup;
  std::string text;
  for (auto &l : rep) {
    this->say_(l);
    text += l + "\n";
  }
  this->saved_ = this->save_report_(text);
  this->say_(this->saved_ ? "Informe guardado: ya se puede apagar." : "No se ha podido guardar el informe.");
  return true;
}

}  // namespace elm327_bt
}  // namespace esphome

#endif  // USE_ESP32

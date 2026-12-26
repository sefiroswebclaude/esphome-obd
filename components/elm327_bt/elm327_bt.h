#pragma once
#ifdef USE_ESP32

#include <atomic>
#include <deque>
#include <string>
#include <vector>

#include <esp_gap_bt_api.h>
#include <esp_spp_api.h>
#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <freertos/stream_buffer.h>
#include <freertos/task.h>

#include "esphome/components/sensor/sensor.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#include "esphome/core/helpers.h"
#include "esphome/core/preferences.h"

namespace esphome {
namespace elm327_bt {

// El diálogo con el ELM327 es lento y bloqueante, así que vive en su propia tarea.
// La tarea nunca toca entidades ni el logger: deja resultados bajo `lock_` y loop() los publica.
class Elm327Bt : public PollingComponent {
 public:
  void setup() override;
  void loop() override;
  void update() override { this->poll_now_ = true; }
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }

  void set_name_filter(const std::string &s) { this->name_filter_ = s; }
  void set_pin_code(const std::string &s) { this->pin_code_ = s; }
  void set_led_pin(int pin) { this->led_pin_ = pin; }
  void set_mac(uint64_t mac) { this->mac_ = mac; this->fixed_mac_ = true; }
  void set_voltage_sensor(sensor::Sensor *s) { this->voltage_.sensor = s; }
  void add_pid_sensor(uint8_t pid, sensor::Sensor *s) { this->pids_.push_back({s, pid}); }
  void set_status_sensor(text_sensor::TextSensor *s) { this->status_.sensor = s; }
  void set_protocol_sensor(text_sensor::TextSensor *s) { this->protocol_.sensor = s; }
  void set_trouble_codes_sensor(text_sensor::TextSensor *s) { this->trouble_.sensor = s; }

  /// Vuelve a escanear todo lo que ofrece el coche. Solo lee.
  void request_scan() { this->scan_now_ = true; }
  /// Escribe en el registro los informes guardados en la memoria flash.
  void print_report();

 protected:
  struct NumberOut {
    sensor::Sensor *sensor{nullptr};
    uint8_t pid{0};
    float value{NAN};
    bool dirty{false};
  };
  struct TextOut {
    text_sensor::TextSensor *sensor{nullptr};
    std::string value;
    bool dirty{false};
  };
  struct Found {
    uint64_t mac;
    std::string name;
  };

  static void gap_cb(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param);
  static void spp_cb(esp_spp_cb_event_t event, esp_spp_cb_param_t *param);
  static void task_entry(void *arg) { static_cast<Elm327Bt *>(arg)->run_(); }

  bool start_bluetooth_();
  void run_();
  bool connect_();
  bool open_(uint64_t mac);
  uint64_t discover_();
  void close_();
  void serve_();
  bool scan_();
  void poll_();
  void invalidate_();

  std::string cmd_(const char *cmd, uint32_t timeout_ms);
  void say_(const std::string &line);
  void set_text_(TextOut &out, const std::string &value);
  void set_number_(NumberOut &out, float value);
  bool save_report_(const std::string &text);
  void update_led_();

  // Configuración
  std::string name_filter_;
  std::string pin_code_;
  uint64_t mac_{0};
  bool fixed_mac_{false};
  int led_pin_{-1};

  // Compartido entre tareas, protegido por lock_
  Mutex lock_;
  std::deque<std::string> lines_;
  std::vector<Found> found_;
  NumberOut voltage_;
  std::vector<NumberOut> pids_;
  TextOut status_, protocol_, trouble_;
  uint64_t mac_to_save_{0};

  // Solo de la tarea
  std::vector<uint8_t> supported_;
  bool scanned_{false};
  bool ecu_awake_{false};
  uint32_t last_ecu_try_{0};

  std::atomic<bool> poll_now_{false}, scan_now_{false}, connected_{false};
  std::atomic<bool> scanning_{false}, saved_{false};

  // Solo del bucle principal
  bool client_seen_{false};
  uint32_t last_line_{0};
  std::atomic<uint32_t> handle_{0};
  uint8_t scn_{0};
  std::string remote_name_;
  EventGroupHandle_t events_{nullptr};
  StreamBufferHandle_t rx_{nullptr};
  ESPPreferenceObject pref_;
};

}  // namespace elm327_bt
}  // namespace esphome

#endif  // USE_ESP32

#pragma once
// Guided calibration page. The page (index.html) runs the steps, does the fit
// and keeps the progress; this serves it and gives it four small endpoints:
//   GET  /calibrate            the page
//   GET  /calibrate/state      readings, last snapshot, calibration in use (JSON)
//   POST /calibrate/snapshot   ?w=grams  average the four cells
//   POST /calibrate/apply      ?t1..t4&coef&tare  use and store a calibration
// Requests arrive on the web server's task. They only read a locked copy, and
// hand anything that acts on the scale to the main loop.

#include <string>

#include "esphome/components/quad_hx711/quad_hx711.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/web_server_base/web_server_base.h"
#include "esphome/core/automation.h"
#include "esphome/core/component.h"
#include "esphome/core/helpers.h"

namespace esphome::cal_page {

struct Calibration {
  float trim[4];
  float coef;  // counts per kg
  float tare;  // counts, empty plate
};

class CalPage : public Component, public AsyncWebHandler {
 public:
  explicit CalPage(web_server_base::WebServerBase *base) : base_(base) {}
  void set_scale(quad_hx711::QuadHX711Sensor *s) { this->scale_ = s; }
  void set_weight(sensor::Sensor *s) { this->weight_ = s; }
  void set_page(const uint8_t *data, size_t len) {
    this->page_ = data;
    this->page_len_ = len;
  }
  /** The calibration in use, for the page to show (main loop). */
  void set_calibration(float coef) { this->coef_ = coef; }
  /** Somebody has had the page open within the last minute (main loop). */
  bool in_use() const;
  Trigger<> *get_active_trigger() { return &this->active_trigger_; }
  Trigger<Calibration> *get_apply_trigger() { return &this->apply_trigger_; }

  void setup() override;
  void loop() override;
  void dump_config() override;
  // Before the hotspot's Wi-Fi page starts: that one answers every GET left over.
  float get_setup_priority() const override { return setup_priority::WIFI - 1.0f; }

  bool canHandle(AsyncWebServerRequest *request) const override;
  void handleRequest(AsyncWebServerRequest *request) override;

 protected:
  struct Status {
    std::string line;
    uint32_t snaps{0};
    uint32_t applied{0};
    float kg{NAN};
    float coef{1.0f};
    uint8_t missing{0};
  };

  web_server_base::WebServerBase *base_;
  quad_hx711::QuadHX711Sensor *scale_{nullptr};
  sensor::Sensor *weight_{nullptr};
  const uint8_t *page_{nullptr};
  size_t page_len_{0};
  float coef_{1.0f};
  uint32_t applied_{0};
  uint32_t last_copy_ms_{0};
  uint32_t last_active_ms_{0};  // main loop only

  Mutex lock_;
  Status status_;
  bool seen_{false};  // under lock_: a page asked for the state

  Trigger<> active_trigger_;
  Trigger<Calibration> apply_trigger_;
};

}  // namespace esphome::cal_page

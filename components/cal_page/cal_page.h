#pragma once
// The box's own two pages, on the web_server's port and login. ESPHome's page
// with every setting is at /?all=1; plain / leads to /status.
//   GET  /status               weight, battery and sleep at a glance (status.html)
//   GET  /status/state         what it shows (JSON from battery::status_json)
//   POST /status/awake         stay awake for another Maintenance Time
// Looking at /status doesn't keep the box awake.
//
// Guided calibration: the page (index.html) runs the steps, does the fit
// and keeps the progress; this serves it and gives it four small endpoints:
//   GET  /calibrate            the page
//   GET  /calibrate/state      readings, last snapshot, calibration in use (JSON);
//                              ?here=1: somebody touched the page since the last one
//   POST /calibrate/snapshot   ?w=grams  average the four cells
//   POST /calibrate/apply      ?t1..t4&coef&tare&boot&gen  use and store a calibration;
//                              409 if the box restarted (boot) or was calibrated
//                              (gen) since the page's first measurement
// It keeps the box awake while in use, but a forgotten tab only for HOLD_MS.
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
  void set_page(const uint8_t *data, size_t len) { this->page_ = {data, len}; }
  void set_status_page(const uint8_t *data, size_t len) { this->status_page_ = {data, len}; }
  /** What /status shows, about once a second (main loop). */
  void set_status(const char *json);
  /** The calibration from on_apply is in flash: only now does the page say so (main loop). */
  void saved() { this->applied_++; }
  /** The calibration in use, for the page to show (main loop). */
  void set_calibration(float coef) { this->coef_ = coef; }
  /** Somebody has had the page open within the last minute (main loop). */
  bool in_use() const;
  Trigger<> *get_active_trigger() { return &this->active_trigger_; }
  Trigger<Calibration> *get_apply_trigger() { return &this->apply_trigger_; }
  Trigger<> *get_awake_trigger() { return &this->awake_trigger_; }

  void setup() override;
  void loop() override;
  void dump_config() override;
  // Before the hotspot's Wi-Fi page starts, which answers every GET left over,
  // and before the web_server (WIFI - 1), which would take /.
  float get_setup_priority() const override { return setup_priority::WIFI - 0.5f; }

  bool canHandle(AsyncWebServerRequest *request) const override;
  void handleRequest(AsyncWebServerRequest *request) override;

 protected:
  struct Page {
    const uint8_t *data{nullptr};
    size_t len{0};
  };
  struct Status {
    std::string line;
    uint32_t snaps{0};
    uint32_t applied{0};
    uint32_t gen{0};
    float kg{NAN};
    float coef{1.0f};
    uint8_t missing{0};
  };

  web_server_base::WebServerBase *base_;
  quad_hx711::QuadHX711Sensor *scale_{nullptr};
  sensor::Sensor *weight_{nullptr};
  Page page_, status_page_;
  void send_page_(AsyncWebServerRequest *request, const Page &page);
  float coef_{1.0f};
  uint32_t boot_{0};     // random, to tell one start from another
  uint32_t gen_{0};      // calibrations taken over since the start
  uint32_t applied_{0};  // of those, how many are in flash
  uint32_t last_copy_ms_{0};
  uint32_t last_active_ms_{0};  // main loop only

  Mutex lock_;
  Status status_;
  // Under lock_, from the web server's task:
  bool seen_{false};    // a page asked for the state
  uint32_t touched_ms_{0};  // somebody used the page; 0 = not since the start
  std::string status_json_{"{}"};

  Trigger<> active_trigger_;
  Trigger<Calibration> apply_trigger_;
  Trigger<> awake_trigger_;
};

}  // namespace esphome::cal_page

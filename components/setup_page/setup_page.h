#pragma once
// The page that sets the box up, on the web_server's port and login. GET /calibrate leads to it.
//   GET  /setup                                 the page (page.html)
//   GET  /setup/state[?here=1]                  JSON; here=1: someone is using the page
//   POST /setup/start, /setup/measure
//   POST /setup/save?zero=&per_kg=&boot=&gen=   raw counts; boot and gen as the state said
//   POST /setup/box?g=&measured=, /setup/lid?g=, /setup/cat?slot=&kg=    404 without `weights`
//   POST /setup/finish?sure=
// Requests arrive on the web server's task: they are judged by a locked copy (setup_logic.h),
// and anything that acts goes to the main loop, where it is judged again.

#include <functional>

#include "esphome/components/scale_source/scale_source.h"
#include "esphome/components/web_server_base/web_server_base.h"
#include "esphome/core/automation.h"
#include "esphome/core/component.h"
#include "esphome/core/helpers.h"
#include "setup_logic.h"

namespace esphome::setup_page {

class SetupPage : public Component, public AsyncWebHandler {
 public:
  explicit SetupPage(web_server_base::WebServerBase *base) : base_(base) {}
  void set_page(const uint8_t *data, size_t len) { this->page_ = data, this->page_len_ = len; }
  void set_scale(scale_source::ScaleSource *scale) { this->scale_ = scale; }
  void set_weights(bool weights) { this->weights_ = weights; }
  void set_facts(std::function<void(Facts &)> &&facts) { this->facts_ = std::move(facts); }
  Trigger<> *get_start_trigger() { return &this->start_trigger_; }
  Trigger<bool> *get_finish_trigger() { return &this->finish_trigger_; }
  Trigger<float, float> *get_save_trigger() { return &this->save_trigger_; }
  Trigger<float, bool> *get_box_trigger() { return &this->box_trigger_; }
  Trigger<float> *get_lid_trigger() { return &this->lid_trigger_; }
  Trigger<int, float> *get_cat_trigger() { return &this->cat_trigger_; }
  Trigger<> *get_touch_trigger() { return &this->touch_trigger_; }

  void setup() override;
  void loop() override;
  void dump_config() override;
  // As box_page: before the hotspot's Wi-Fi page and the web_server.
  float get_setup_priority() const override { return setup_priority::WIFI - 0.5f; }

  bool canHandle(AsyncWebServerRequest *request) const override;
  void handleRequest(AsyncWebServerRequest *request) override;

 protected:
  /** The box as it is now (main loop). */
  State read_();
  /** Puts read_() in the copy, and takes back what `done` marked as waiting. */
  void refresh_(const std::function<void(State &)> &done = nullptr);
  /** Someone uses the page (main loop). */
  void touch_();
  /** Something was stored: count it in `saved` once it is in flash. */
  void sync_soon_() { this->sync_due_ = true, this->sync_from_ms_ = millis(); }
  void post_(AsyncWebServerRequest *request, const StringRef &url);

  web_server_base::WebServerBase *base_;
  scale_source::ScaleSource *scale_{nullptr};
  std::function<void(Facts &)> facts_;
  const uint8_t *page_{nullptr};
  size_t page_len_{0};
  bool weights_{true};
  Mutex lock_;
  State state_;  // under lock_
  uint32_t boot_{0}, saved_{0};
  uint32_t read_ms_{0}, touched_ms_{0}, sync_from_ms_{0};
  bool touched_{false}, sync_due_{false};
  Trigger<> start_trigger_, touch_trigger_;
  Trigger<bool> finish_trigger_;
  Trigger<float, float> save_trigger_;
  Trigger<float, bool> box_trigger_;
  Trigger<float> lid_trigger_;
  Trigger<int, float> cat_trigger_;
};

}  // namespace esphome::setup_page

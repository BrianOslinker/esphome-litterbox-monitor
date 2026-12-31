#pragma once
// The box's own page, on the web_server's port and login. ESPHome's page with
// every reading and setting is at /?all=1; plain / leads to /status.
//   GET  /status           what is wrong, if anything, and the readings (status.html)
//   GET  /status/state     what it shows, as JSON; status.html says which fields
//   POST /status/restart
//   POST /status/awake     only on a box that sleeps
// Requests arrive on the web server's task: they read a locked copy, and hand
// anything that acts to the main loop.

#include <string>

#include "esphome/components/litterbox/litterbox.h"
#include "esphome/components/web_server_base/web_server_base.h"
#include "esphome/core/automation.h"
#include "esphome/core/component.h"
#include "esphome/core/helpers.h"
#include "status_json.h"

namespace esphome::box_page {

class BoxPage : public Component, public AsyncWebHandler {
 public:
  explicit BoxPage(web_server_base::WebServerBase *base) : base_(base) {}
  void set_page(const uint8_t *data, size_t len) { this->page_ = data, this->page_len_ = len; }
  void set_litterbox(litterbox::Litterbox *box) { this->box_ = box; }
  void set_title(const char *title) { this->title_ = title; }
  void set_sleeps(bool sleeps) { this->sleeps_ = sleeps; }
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
  /** What /status shows, from the box as it is now (main loop). */
  Status read_() const;

  web_server_base::WebServerBase *base_;
  litterbox::Litterbox *box_{nullptr};
  const char *title_{""};
  uint32_t read_ms_{0};
  const uint8_t *page_{nullptr};
  size_t page_len_{0};
  bool sleeps_{false};
  Mutex lock_;
  std::string json_;  // under lock_; empty until the first loop()
  Trigger<> awake_trigger_;
};

}  // namespace esphome::box_page

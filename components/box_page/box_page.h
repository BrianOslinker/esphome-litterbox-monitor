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

#include "esphome/components/web_server_base/web_server_base.h"
#include "esphome/core/automation.h"
#include "esphome/core/component.h"
#include "esphome/core/helpers.h"

namespace esphome::box_page {

class BoxPage : public Component, public AsyncWebHandler {
 public:
  explicit BoxPage(web_server_base::WebServerBase *base) : base_(base) {}
  void set_page(const uint8_t *data, size_t len) { this->page_ = data, this->page_len_ = len; }
  void set_sleeps(bool sleeps) { this->sleeps_ = sleeps; }
  /** What /status shows, about once a second (main loop). */
  void set_status(const char *json);
  Trigger<> *get_awake_trigger() { return &this->awake_trigger_; }
  Trigger<> *get_restart_trigger() { return &this->restart_trigger_; }

  void setup() override;
  void dump_config() override;
  // Before the hotspot's Wi-Fi page starts, which answers every GET left over,
  // and before the web_server (WIFI - 1), which would take /.
  float get_setup_priority() const override { return setup_priority::WIFI - 0.5f; }

  bool canHandle(AsyncWebServerRequest *request) const override;
  void handleRequest(AsyncWebServerRequest *request) override;

 protected:
  web_server_base::WebServerBase *base_;
  const uint8_t *page_{nullptr};
  size_t page_len_{0};
  bool sleeps_{false};
  Mutex lock_;
  std::string json_;  // under lock_; empty until the first set_status()
  Trigger<> awake_trigger_;
  Trigger<> restart_trigger_;
};

}  // namespace esphome::box_page

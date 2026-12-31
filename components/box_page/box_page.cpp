#include "box_page.h"

#include <esp_system.h>
#include <esp_timer.h>

#include "esphome/components/litterbox/app_build.h"
#include "esphome/core/application.h"
#include "esphome/core/defines.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#ifdef USE_MQTT
#include "esphome/components/mqtt/mqtt_client.h"
#endif
#ifdef USE_WIFI
#include "esphome/components/wifi/wifi_component.h"
#endif

namespace esphome::box_page {

static const char *const TAG = "box_page";

// So that the answer to /status/restart gets out first.
static const uint32_t RESTART_AFTER_MS = 500;

// By esp_reset_reason(), in the words of ESPHome's debug component.
static const char *const RESET_REASONS[] = {
    "unknown source",     "power-on event",     "external pin",  "software via esp_restart",
    "exception/panic",    "interrupt watchdog", "task watchdog", "other watchdogs",
    "exiting deep sleep mode", "brownout",      "SDIO",          "USB peripheral",
    "JTAG",               "efuse error",        "power glitch detected", "CPU lock up",
};

void BoxPage::setup() {
  this->base_->init();
  this->base_->add_handler(this);
}

void BoxPage::dump_config() { ESP_LOGCONFIG(TAG, "Page: /status (%u bytes)", static_cast<unsigned>(this->page_len_)); }

void BoxPage::loop() {
  const uint32_t now = millis();
  if (this->read_ms_ != 0 && now - this->read_ms_ < 1000) return;
  this->read_ms_ = now;
  std::string json = status_json(this->read_());
  LockGuard guard(this->lock_);
  this->json_ = std::move(json);
}

Status BoxPage::read_() const {
  const litterbox::Litterbox &box = *this->box_;
  const litterbox::BoxStatus b = box.status();
  Status s;
  s.name = this->title_;
  s.kg = box.on_scale_kg();
  s.calibrated = box.calibration().valid();
  s.cat = std::isfinite(s.kg) && b.cat_inside;
  s.box_state = b.box_state;
  s.lid_off = get_box_monitor().lid_off();
  s.visit = box.event_open();
  s.held = get_visit_store().held();
  s.problem = box.scale_problem();
  s.unstable = b.base_unstable;
  s.cal_at = static_cast<uint32_t>(box.calibration().at);
  s.drift_g = b.zero_drift_g;
  s.wobble_g = b.wobble_g;
  s.wobble_max_g = box.wobble_max();
#ifdef USE_WIFI
  if (wifi::global_wifi_component->is_connected()) s.rssi = wifi::global_wifi_component->wifi_rssi();
#endif
#ifdef USE_MQTT
  s.broker = mqtt::global_mqtt_client != nullptr && mqtt::global_mqtt_client->is_connected();
#endif
  s.pending = get_visit_store().pending();
  s.clock = box.now() != 0;
  s.fw = litterbox::running_build();
  s.uptime_s = static_cast<uint32_t>(esp_timer_get_time() / 1000000);
  const size_t reason = esp_reset_reason();
  s.reset = RESET_REASONS[reason < sizeof(RESET_REASONS) / sizeof(RESET_REASONS[0]) ? reason : 0];
  return s;
}

bool BoxPage::canHandle(AsyncWebServerRequest *request) const {
  char buf[AsyncWebServerRequest::URL_BUF_SIZE];
  StringRef url = request->url_to(buf);
  if (request->method() == HTTP_GET) {
    // Needs a value (/?all=1): hasArg() doesn't see a bare name.
    if (url == "/") return !request->hasArg("all");
    return url == "/status" || url == "/status/" || url == "/status/state";
  }
  if (request->method() == HTTP_POST) return url == "/status/restart" || (this->sleeps_ && url == "/status/awake");
  return false;
}

void BoxPage::handleRequest(AsyncWebServerRequest *request) {
  char buf[AsyncWebServerRequest::URL_BUF_SIZE];
  StringRef url = request->url_to(buf);
  if (url == "/") {
    request->redirect("/status");
    return;
  }
  if (url == "/status/state") {
    std::string json;
    {
      LockGuard guard(this->lock_);
      json = this->json_;
    }
    if (json.empty())
      request->send(503);
    else
      request->send(200, "application/json", json.c_str());
    return;
  }
  if (url == "/status/restart") {
    ESP_LOGI(TAG, "Restart asked for on the page");
    this->defer([this]() { this->set_timeout("restart", RESTART_AFTER_MS, []() { App.safe_reboot(); }); });
    request->send(200);
    return;
  }
  if (url == "/status/awake") {
    this->defer([this]() { this->awake_trigger_.trigger(); });
    request->send(200);
    return;
  }
  auto *response = request->beginResponse(200, "text/html", this->page_, this->page_len_);
  response->addHeader("Content-Encoding", "gzip");
  response->addHeader("Cache-Control", "no-cache");
  request->send(response);
}

}  // namespace esphome::box_page

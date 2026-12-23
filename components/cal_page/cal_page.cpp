#include "cal_page.h"

#include <cinttypes>
#include <cmath>
#include <cstdio>

#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace esphome::cal_page {

static const char *const TAG = "cal_page";
static const uint16_t SNAPSHOT_SAMPLES = 50;  // 5 s at 10 SPS
static const uint32_t ACTIVE_EVERY_MS = 30000;
static const uint32_t HOLD_MS = 15 * 60000;  // index.html stops asking after as long

void CalPage::setup() {
  this->boot_ = random_uint32();
  this->base_->init();
  this->base_->add_handler(this);
}

void CalPage::dump_config() {
  ESP_LOGCONFIG(TAG, "Pages: /status (%u bytes), /calibrate (%u bytes)", static_cast<unsigned>(this->status_page_.len),
                static_cast<unsigned>(this->page_.len));
}

void CalPage::set_status(const char *json) {
  LockGuard guard(this->lock_);
  this->status_json_ = json;
}

void CalPage::loop() {
  uint32_t now = millis();
  if (now - this->last_copy_ms_ < 100) return;
  this->last_copy_ms_ = now;
  bool seen;
  {
    LockGuard guard(this->lock_);
    if (this->status_.snaps != this->scale_->snapshot_count()) {
      this->status_.line = this->scale_->snapshot_line();
      this->status_.snaps = this->scale_->snapshot_count();
    }
    this->status_.applied = this->applied_;
    this->status_.gen = this->gen_;
    this->status_.kg = this->weight_->state;
    this->status_.coef = this->coef_;
    this->status_.missing = this->scale_->missing_mask();
    seen = this->seen_ && this->touched_ms_ != 0 && now - this->touched_ms_ < HOLD_MS;
    this->seen_ = false;
  }
  if (seen && (this->last_active_ms_ == 0 || now - this->last_active_ms_ >= ACTIVE_EVERY_MS)) {
    this->last_active_ms_ = now | 1;
    this->active_trigger_.trigger();
  }
}

bool CalPage::in_use() const {
  return this->last_active_ms_ != 0 && millis() - this->last_active_ms_ < 2 * ACTIVE_EVERY_MS;
}

bool CalPage::canHandle(AsyncWebServerRequest *request) const {
  char buf[AsyncWebServerRequest::URL_BUF_SIZE];
  StringRef url = request->url_to(buf);
  if (request->method() == HTTP_GET) {
    // Needs a value (/?all=1): hasArg() doesn't see a bare name.
    if (url == "/") return !request->hasArg("all");
    return url == "/calibrate" || url == "/calibrate/" || url == "/calibrate/state" || url == "/status" ||
           url == "/status/" || url == "/status/state";
  }
  if (request->method() == HTTP_POST)
    return url == "/calibrate/snapshot" || url == "/calibrate/apply" || url == "/status/awake";
  return false;
}

static bool number_arg(AsyncWebServerRequest *request, const char *name, float *out) {
  if (!request->hasArg(name)) return false;
  auto v = parse_number<float>(request->arg(name));
  if (!v.has_value() || !std::isfinite(*v)) return false;
  *out = *v;
  return true;
}

static bool same_arg(AsyncWebServerRequest *request, const char *name, uint32_t want) {
  if (!request->hasArg(name)) return false;
  auto v = parse_number<uint32_t>(request->arg(name));
  return v.has_value() && *v == want;
}

void CalPage::send_page_(AsyncWebServerRequest *request, const Page &page) {
  auto *response = request->beginResponse(200, "text/html", page.data, page.len);
  response->addHeader("Content-Encoding", "gzip");
  response->addHeader("Cache-Control", "no-cache");
  request->send(response);
}

void CalPage::handleRequest(AsyncWebServerRequest *request) {
  char url_buf[AsyncWebServerRequest::URL_BUF_SIZE];
  StringRef url = request->url_to(url_buf);

  if (url == "/") {
    request->redirect("/status");
    return;
  }
  if (url == "/status" || url == "/status/") {
    this->send_page_(request, this->status_page_);
    return;
  }
  if (url == "/status/state") {
    std::string json;
    {
      LockGuard guard(this->lock_);
      json = this->status_json_;
    }
    request->send(200, "application/json", json.c_str());
    return;
  }
  if (url == "/status/awake") {
    this->defer([this]() { this->awake_trigger_.trigger(); });
    request->send(200);
    return;
  }

  bool polled = url == "/calibrate/state";
  if (!polled || request->hasArg("here")) {
    LockGuard guard(this->lock_);
    this->touched_ms_ = millis() | 1;
  }

  if (polled) {
    Status s;
    {
      LockGuard guard(this->lock_);
      s = this->status_;
      this->seen_ = true;
    }
    char kg[16] = "null";
    if (std::isfinite(s.kg)) snprintf(kg, sizeof(kg), "%.4f", s.kg);
    char out[480];
    snprintf(out, sizeof(out),
             "{\"up\":%" PRIu32 ",\"boot\":%" PRIu32 ",\"gen\":%" PRIu32 ",\"snaps\":%" PRIu32 ",\"applied\":%" PRIu32
             ",\"miss\":%u,\"kg\":%s,\"cal\":{\"coef\":%.3f},\"line\":\"%s\"}",
             millis(), this->boot_, s.gen, s.snaps, s.applied, s.missing, kg, s.coef, s.line.c_str());
    request->send(200, "application/json", out);
    return;
  }

  if (url == "/calibrate/snapshot") {
    float w;
    if (!number_arg(request, "w", &w) || w < 0.0f || w > 20000.0f) {
      request->send(400);
      return;
    }
    this->defer([this, w]() { this->scale_->start_snapshot(SNAPSHOT_SAMPLES, w); });
    request->send(200);
    return;
  }

  if (url == "/calibrate/apply") {
    Calibration c{};
    static const char *const NAMES[4] = {"t1", "t2", "t3", "t4"};
    bool ok = number_arg(request, "coef", &c.coef) && c.coef > 1.0f && number_arg(request, "tare", &c.tare);
    // The Cell Trim settings take -3 to 3.
    for (int i = 0; ok && i < 4; i++)
      ok = number_arg(request, NAMES[i], &c.trim[i]) && std::fabs(c.trim[i]) >= 0.05f && std::fabs(c.trim[i]) <= 3.0f;
    if (!ok) {
      request->send(400);
      return;
    }
    // Zeros and wiring can both have changed over a restart, and somebody
    // else's newer calibration is not this page's to replace.
    uint32_t gen;
    {
      LockGuard guard(this->lock_);
      gen = this->status_.gen;
    }
    if (!same_arg(request, "boot", this->boot_) || !same_arg(request, "gen", gen)) {
      request->send(409);
      return;
    }
    this->defer([this, c]() {
      ESP_LOGI(TAG, "New calibration: trims %.4f %.4f %.4f %.4f, %.1f counts/kg, tare %.1f", c.trim[0], c.trim[1],
               c.trim[2], c.trim[3], c.coef, c.tare);
      this->gen_++;
      this->apply_trigger_.trigger(c);  // ends in saved()
    });
    request->send(200);
    return;
  }

  this->send_page_(request, this->page_);
}

}  // namespace esphome::cal_page

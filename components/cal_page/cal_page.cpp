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

void CalPage::setup() {
  this->base_->init();
  this->base_->add_handler(this);
}

void CalPage::dump_config() {
  ESP_LOGCONFIG(TAG, "Calibration page: /calibrate (%u bytes)", static_cast<unsigned>(this->page_len_));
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
    this->status_.kg = this->weight_->state;
    this->status_.coef = this->coef_;
    this->status_.missing = this->scale_->missing_mask();
    seen = this->seen_;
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
  if (request->method() == HTTP_GET) return url == "/calibrate" || url == "/calibrate/" || url == "/calibrate/state";
  if (request->method() == HTTP_POST) return url == "/calibrate/snapshot" || url == "/calibrate/apply";
  return false;
}

static bool number_arg(AsyncWebServerRequest *request, const char *name, float *out) {
  if (!request->hasArg(name)) return false;
  auto v = parse_number<float>(request->arg(name));
  if (!v.has_value() || !std::isfinite(*v)) return false;
  *out = *v;
  return true;
}

void CalPage::handleRequest(AsyncWebServerRequest *request) {
  char url_buf[AsyncWebServerRequest::URL_BUF_SIZE];
  StringRef url = request->url_to(url_buf);

  if (url == "/calibrate/state") {
    Status s;
    {
      LockGuard guard(this->lock_);
      s = this->status_;
      this->seen_ = true;
    }
    char kg[16] = "null";
    if (std::isfinite(s.kg)) snprintf(kg, sizeof(kg), "%.4f", s.kg);
    char out[420];
    snprintf(out, sizeof(out),
             "{\"up\":%" PRIu32 ",\"snaps\":%" PRIu32 ",\"applied\":%" PRIu32
             ",\"miss\":%u,\"kg\":%s,\"cal\":{\"coef\":%.3f},\"line\":\"%s\"}",
             millis(), s.snaps, s.applied, s.missing, kg, s.coef, s.line.c_str());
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
    this->defer([this, c]() {
      ESP_LOGI(TAG, "New calibration: trims %.4f %.4f %.4f %.4f, %.1f counts/kg, tare %.1f", c.trim[0], c.trim[1],
               c.trim[2], c.trim[3], c.coef, c.tare);
      this->apply_trigger_.trigger(c);
      this->applied_++;
    });
    request->send(200);
    return;
  }

  auto *response = request->beginResponse(200, "text/html", this->page_, this->page_len_);
  response->addHeader("Content-Encoding", "gzip");
  response->addHeader("Cache-Control", "no-cache");
  request->send(response);
}

}  // namespace esphome::cal_page

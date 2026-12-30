#include "setup_page.h"

#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "esphome/core/preferences.h"

namespace esphome::setup_page {

static const char *const TAG = "setup_page";

static const uint32_t CAPTURE_MS = 5000;
// Globals hand their values to the preferences once a second.
static const uint32_t SYNC_AFTER_MS = 1500;

void SetupPage::setup() {
  this->boot_ = random_uint32();
  this->refresh_();
  this->base_->init();
  this->base_->add_handler(this);
}

void SetupPage::dump_config() {
  ESP_LOGCONFIG(TAG, "Page: /setup (%u bytes)", static_cast<unsigned>(this->page_len_));
}

void SetupPage::loop() {
  const uint32_t now = millis();
  if (now - this->read_ms_ >= 200) this->refresh_();
  if (!this->sync_due_) return;
  Facts facts;
  this->facts_(facts);
  // A weight that waits for a visit to end isn't stored yet.
  if (facts.cats_waiting) {
    this->sync_from_ms_ = now;
  } else if (now - this->sync_from_ms_ >= SYNC_AFTER_MS) {
    this->sync_due_ = false;
    if (global_preferences->sync()) {
      this->saved_++;
      this->refresh_();
    } else {
      ESP_LOGE(TAG, "Not written to flash");
    }
  }
}

State SetupPage::read_() {
  State s;
  this->facts_(s.facts);
  s.facts.diff_g = box::judged_level().delta_g;
  s.boot = this->boot_;
  s.gen = box::calibration_count();
  s.up = static_cast<uint32_t>(millis_64() / 1000);
  s.saved = this->saved_;
  s.cells = this->scale_->cells();
  s.held = box::setup_hold().on;
  s.weights = this->weights_;
  s.measuring = this->scale_->measuring();
  s.has_capture = this->scale_->capture(&s.capture);
  return s;
}

void SetupPage::refresh_(const std::function<void(State &)> &done) {
  this->read_ms_ = millis();
  State s = this->read_();
  LockGuard guard(this->lock_);
  s.waiting = this->state_.waiting;
  s.measure_waiting = this->state_.measure_waiting;
  s.saving = this->state_.saving;
  if (done) done(s);
  this->state_ = s;
}

void SetupPage::touch_() {
  const uint32_t now = millis();
  if (box::setup_hold().on) box::setup_hold().touched_ms = now;
  if (this->touched_ && now - this->touched_ms_ < 30000) return;
  this->touched_ = true;
  this->touched_ms_ = now;
  this->touch_trigger_.trigger();
}

bool SetupPage::canHandle(AsyncWebServerRequest *request) const {
  char buf[AsyncWebServerRequest::URL_BUF_SIZE];
  StringRef url = request->url_to(buf);
  if (request->method() == HTTP_GET)
    return url == "/setup" || url == "/setup/" || url == "/setup/state" || url == "/calibrate";
  if (request->method() == HTTP_POST)
    return url == "/setup/start" || url == "/setup/measure" || url == "/setup/save" || url == "/setup/box" ||
           url == "/setup/lid" || url == "/setup/cat" || url == "/setup/finish";
  return false;
}

void SetupPage::handleRequest(AsyncWebServerRequest *request) {
  char buf[AsyncWebServerRequest::URL_BUF_SIZE];
  StringRef url = request->url_to(buf);
  if (request->method() == HTTP_POST) {
    this->post_(request, url);
    return;
  }
  if (url == "/calibrate") {
    request->redirect("/setup");
    return;
  }
  if (url == "/setup/state") {
    if (request->arg("here") == "1") this->defer([this]() { this->touch_(); });
    State s;
    {
      LockGuard guard(this->lock_);
      s = this->state_;
    }
    request->send(200, "application/json", state_json(s).c_str());
    return;
  }
  auto *response = request->beginResponse(200, "text/html", this->page_, this->page_len_);
  response->addHeader("Content-Encoding", "gzip");
  response->addHeader("Cache-Control", "no-cache");
  request->send(response);
}

// Each branch: judge by the copy, mark what is on its way, and judge again on the main
// loop by the box as it is then.
void SetupPage::post_(AsyncWebServerRequest *request, const StringRef &url) {
  int code;
  if (url == "/setup/start") {
    {
      LockGuard guard(this->lock_);
      code = check_start(this->state_);
      if (code == 200) this->state_.waiting++;
    }
    if (code == 200)
      this->defer([this]() {
        if (check_start(this->read_()) == 200) this->start_trigger_.trigger();
        this->touch_();
        this->refresh_([](State &s) { s.waiting--; });
      });
  } else if (url == "/setup/finish") {
    const std::string sure_s = request->arg("sure");
    bool sure;
    {
      LockGuard guard(this->lock_);
      code = check_finish(sure_s, this->state_, &sure);
      if (code == 200) this->state_.waiting++;
    }
    if (code == 200)
      this->defer([this, sure_s]() {
        bool sure;
        if (check_finish(sure_s, this->read_(), &sure) == 200) this->finish_trigger_.trigger(sure);
        this->touch_();
        this->refresh_([](State &s) { s.waiting--; });
      });
  } else if (url == "/setup/measure") {
    {
      LockGuard guard(this->lock_);
      code = check_measure(this->state_);
      if (code == 200) this->state_.measure_waiting = true;
    }
    if (code == 200)
      this->defer([this]() {
        if (check_measure(this->read_()) == 200) this->scale_->start_capture(CAPTURE_MS);
        this->touch_();
        this->refresh_([](State &s) { s.measure_waiting = false; });
      });
  } else if (url == "/setup/save") {
    const std::string zero_s = request->arg("zero"), per_kg_s = request->arg("per_kg"), boot_s = request->arg("boot"),
                      gen_s = request->arg("gen");
    float zero, per_kg;
    {
      LockGuard guard(this->lock_);
      code = check_save(zero_s, per_kg_s, boot_s, gen_s, this->state_, &zero, &per_kg);
      if (code == 200) this->state_.saving = true;
    }
    if (code == 200)
      this->defer([this, zero_s, per_kg_s, boot_s, gen_s]() {
        float zero, per_kg;
        if (check_save(zero_s, per_kg_s, boot_s, gen_s, this->read_(), &zero, &per_kg) == 200) {
          const uint32_t was = box::calibration_count();
          this->save_trigger_.trigger(zero, per_kg);
          if (box::calibration_count() != was) this->sync_soon_();
        }
        this->touch_();
        this->refresh_([](State &s) { s.saving = false; });
      });
  } else if (url == "/setup/box") {
    const std::string g_s = request->arg("g"), measured_s = request->arg("measured");
    float g;
    bool measured;
    {
      LockGuard guard(this->lock_);
      code = check_box(g_s, measured_s, this->state_, &g, &measured);
    }
    if (code == 200)
      this->defer([this, g_s, measured_s]() {
        float g;
        bool measured;
        if (check_box(g_s, measured_s, this->read_(), &g, &measured) == 200) {
          this->box_trigger_.trigger(g, measured);
          this->sync_soon_();
        }
        this->touch_();
        this->refresh_();
      });
  } else if (url == "/setup/lid") {
    const std::string g_s = request->arg("g");
    float g;
    {
      LockGuard guard(this->lock_);
      code = check_lid(g_s, this->state_, &g);
    }
    if (code == 200)
      this->defer([this, g]() {
        this->lid_trigger_.trigger(g);
        this->sync_soon_();
        this->touch_();
        this->refresh_();
      });
  } else {
    const std::string slot_s = request->arg("slot"), kg_s = request->arg("kg");
    int slot;
    float kg;
    {
      LockGuard guard(this->lock_);
      code = check_cat(slot_s, kg_s, this->state_, &slot, &kg);
    }
    if (code == 200)
      this->defer([this, slot, kg]() {
        this->cat_trigger_.trigger(slot, kg);
        this->sync_soon_();
        this->touch_();
        this->refresh_();
      });
  }
  request->send(code);
}

}  // namespace esphome::setup_page

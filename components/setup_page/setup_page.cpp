#include "setup_page.h"

#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "esphome/core/preferences.h"

namespace esphome::setup_page {

static_assert(CATS == static_cast<int>(litterbox::MAX_CATS));

static const char *const TAG = "setup_page";

static const uint32_t CAPTURE_MS = 5000;
// Collects what follows shortly after, to write the flash once.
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
  // A weight that waits for a visit to end isn't stored yet.
  if (this->box_->cats_changing()) {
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

Facts SetupPage::facts_() const {
  const litterbox::Litterbox &box = *this->box_;
  Facts f;
  f.kg = box.on_scale_kg();
  f.answer = box.setup_answer();
  f.finishing = box.setup_finishing();
  f.doubt = box.setup_doubt();
  f.diff_g = box.setup_diff_g();
  const auto cal = box.calibration();
  f.cal = {cal.zero_counts, cal.counts_per_kg};
  f.box_g = box.empty_box_weight()->state;
  f.lid_g = box.lid_weight()->state;
  for (int i = 0; i < CATS; i++) f.cats[i] = {box.cat_name(i), box.cat_weight(i)};
  f.cats_waiting = box.cats_changing();
  // Not whether the box is there: that goes by the stored box weight, which this is here to correct.
  if (std::isfinite(f.kg) && box.at_rest()) f.plate_g = f.kg * 1000.0f;
  f.plate_tol_g = get_box_monitor().config().empty_tol_g;
  return f;
}

State SetupPage::read_() {
  State s;
  s.facts = this->facts_();
  s.boot = this->boot_;
  s.gen = this->box_->calibration_count();
  s.up = static_cast<uint32_t>(millis_64() / 1000);
  s.saved = this->saved_;
  s.cells = this->scale_->cells();
  s.held = this->box_->setting_up();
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
  this->box_->setup_touch();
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
        if (check_start(this->read_()) == 200) this->box_->setup_start();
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
        if (check_finish(sure_s, this->read_(), &sure) == 200) this->box_->setup_finish(sure);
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
          const uint32_t was = this->box_->calibration_count();
          this->box_->set_calibration(zero, per_kg);
          if (this->box_->calibration_count() != was) this->sync_soon_();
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
          if (this->box_->set_empty_box(g, measured)) this->sync_soon_();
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
        this->box_->lid_weight()->change(g);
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
        if (this->box_->set_cat_weight(slot, kg)) this->sync_soon_();
        this->touch_();
        this->refresh_();
      });
  }
  request->send(code);
}

}  // namespace esphome::setup_page

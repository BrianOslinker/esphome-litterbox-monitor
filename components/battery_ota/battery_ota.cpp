#include "battery_ota.h"

#include <cinttypes>

#include <esp_app_desc.h>
#include <esp_idf_version.h>
#include <esp_ota_ops.h>
#include <esp_random.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs.h>
#include <sdkconfig.h>

#include "esphome/components/json/json_util.h"
#include "esphome/components/wifi/wifi_component.h"
#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#include "sleep_watchdog.h"
#include "battery_power.h"  // the broker echo, running_build()

#ifndef USE_OTA_ROLLBACK
#error "battery_ota: USE_OTA_ROLLBACK is not defined, so ESPHome would accept a new firmware at once"
#endif
#if !defined(CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE) || !defined(CONFIG_BOOTLOADER_WDT_DISABLE_IN_USER_CODE)
#error "battery_ota: the bootloader options for undoing a bad update are not in sdkconfig"
#endif
#if !defined(CONFIG_ESP_TASK_WDT_INIT) || !defined(CONFIG_ESP_TASK_WDT_PANIC) || !defined(USE_ESP32_TASK_WDT)
#error "battery_ota: a hang must reset the chip, so the task watchdog has to stay on"
#endif
#if ESP_IDF_VERSION != ESP_IDF_VERSION_VAL(6, 1, 1)
#error "battery_ota was checked against ESP-IDF 6.1.1 (bootloader_utility.c, esp_ota_ops.c, startup_funcs.c)"
#endif

namespace esphome::battery_ota {

static const char *const TAG = "battery_ota";

// A namespace of its own: ESPHome erases its own one when it can't read it.
static const char *const NVS_NAMESPACE = "box2_ota";
static const char *const NVS_KEY = "record";

static const uint32_t TEST_EVERY_MS = 50;
static const uint32_t RETRY_MS = 1000;
static const uint32_t CALIBRATION_EVERY_MS = 1000;
static const uint32_t ECHO_TIMEOUT_MS = 15000;
static const uint32_t NOTICE_WAIT_MS = 2000;
// A finished download waits this long for word that the update is still wanted.
static const uint32_t SETTLE_LIMIT_MS = 30000;
// How long after the deadline the RTC watchdog resets the chip: going back
// first checks the other image and writes to flash, a second or two.
static const uint32_t BACKSTOP_MS = battery::SELF_TEST_LIMIT_MS + 30000;
static const uint32_t DEADLINE_STACK = 8192;  // it verifies an app image, as the main loop does elsewhere

// Kept through deep sleep, false after any other reset: lets a wake skip
// reading the image state from flash.
RTC_DATA_ATTR static bool s_rtc_on_trial = false;
// The same for probation: the idle checks go back to sleep without the record.
RTC_DATA_ATTR static bool s_rtc_on_probation = false;

// Our own waiter: battery::echo() belongs to the visit store's task. Used for the
// self-test on trial, and for the notice otherwise.
static battery::Echo s_echo;

/** From here on, sleep under the watchdog or not (battery::enter_sleep()). */
static void guard_sleep(bool on) {
  s_rtc_on_probation = on;
  battery::sleep_watchdog() = on ? +[](uint32_t ms) { set_rtc_watchdog(ms, true); } : nullptr;
}

static esp_ota_img_states_t image_state() {
  esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
  esp_ota_get_state_partition(esp_ota_get_running_partition(), &state);
  return state;
}

/** Has the boot slot been set to the other image since the last download began? (That begins by clearing this.) */
static bool other_slot_was_set() {
  esp_ota_img_states_t state;
  return esp_ota_get_state_partition(esp_ota_get_next_update_partition(nullptr), &state) == ESP_OK;
}

/** Did a crash or a hang cause this start? Not a brownout: an empty battery is not the image's fault. */
static bool crashed() {
  switch (esp_reset_reason()) {
    case ESP_RST_PANIC:
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
    case ESP_RST_CPU_LOCKUP:
      return true;
    default:
      return false;
  }
}

static uint32_t since_start_ms() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }

void BatteryOta::start() {
#if BATTERY_ULP
  // Before anything here can go back to the other firmware, which may not know
  // about the ULP and uses the same memory for something else.
  battery::ulp::stop();
#endif
  const bool woke = esp_reset_reason() == ESP_RST_DEEPSLEEP;
  if (woke && !s_rtc_on_trial) {
    set_rtc_watchdog(0);
    guard_sleep(s_rtc_on_probation);
    return;
  }
  // NEW: a bootloader without undo started it. We can still go back ourselves,
  // though not if this image dies before it gets here.
  const esp_ota_img_states_t state = image_state();
  const bool trial = state == ESP_OTA_IMG_PENDING_VERIFY || state == ESP_OTA_IMG_NEW;
  const bool aborted = state == ESP_OTA_IMG_ABORTED || state == ESP_OTA_IMG_INVALID;
  const battery::Image image = trial     ? battery::Image::TRIAL
                            : aborted ? battery::Image::ABORTED
                                      : battery::Image::SETTLED;
  set_rtc_watchdog(trial ? BACKSTOP_MS : 0);
  battery::on_trial() = trial;
  s_rtc_on_trial = trial;

  this->load_();
  battery::OtaRecord r = this->record_;
  const battery::Start next = battery::on_start(r, battery::running_build(), image, woke, other_slot_was_set(), crashed());
  this->store_(r);
  if (!trial) {
    if (next == battery::Start::GO_BACK) this->undo_accepted_();
    return;
  }

  this->update_lock_.try_acquire();  // see block_uploads_()
  ESP_LOGW(TAG, "New firmware %s on trial: Wi-Fi, broker and scale have to work within %" PRIu32 " s",
           battery::running_build(), battery::SELF_TEST_LIMIT_MS / 1000);
  if (state == ESP_OTA_IMG_NEW)
    ESP_LOGW(TAG, "This box's bootloader can't undo an update. Flash it once over USB to replace the bootloader");
  if (next == battery::Start::GO_BACK) {
    this->decided_ = true;
    this->go_back_(r.reason);
    return;
  }
  // Above the main loop's priority (1), on either core.
  if (xTaskCreate(deadline_task, "battery_trial", DEADLINE_STACK, this, 5, nullptr) != pdPASS)
    ESP_LOGE(TAG, "No memory for the deadline task: only the RTC watchdog ends a failed trial");
}

void BatteryOta::load_() {
  if (this->loaded_) return;
  this->loaded_ = true;
  nvs_handle_t nvs;
  if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) return;  // nothing stored yet
  size_t len = sizeof(this->stored_.data);
  if (nvs_get_blob(nvs, NVS_KEY, this->stored_.data, &len) == ESP_OK) this->stored_.len = len;
  this->record_ = this->stored_.get();
  nvs_close(nvs);
}

bool BatteryOta::store_(const battery::OtaRecord &record) {
  this->load_();
  this->record_ = record;
  guard_sleep(battery::on_probation(record, battery::running_build()));
  battery::RecordBlob blob = this->stored_;
  if (!blob.put(record)) return true;
  nvs_handle_t nvs;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
  if (err == ESP_OK) {
    err = nvs_set_blob(nvs, NVS_KEY, blob.data, blob.len);
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
  }
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Could not store the update record: %s", esp_err_to_name(err));
    return false;
  }
  this->stored_ = blob;
  return true;
}

void BatteryOta::setup() {
  this->load_();
  this->told_ = this->report();
  // Full wakes only: an idle check never gets as far as setup().
  this->set_interval(CALIBRATION_EVERY_MS, [this]() { this->note_calibration_(); });
  if (battery::may_sleep() && !this->announce_) this->disable_loop();
}

/**
 * An accepted image keeps the record's "this box was calibrated" up to date, so
 * that the next one on trial can tell a calibration it lost from one that was
 * never there or that somebody reset. A new image on trial leaves it alone.
 */
void BatteryOta::note_calibration_() {
  if (battery::on_trial()) return;
  const bool now = battery::calibrated(this->cal_coef_());
  if (now == this->record_.was_calibrated()) return;
  battery::OtaRecord r = this->record_;
  r.set_calibrated(now);
  this->store_(r);
}

void BatteryOta::loop() {
  if (this->announce_.exchange(false)) {
    this->update_lock_.release();
    this->decision_ = this->decide_({});
    this->told_ = this->report();
    this->accepted_trigger_.trigger();
    this->disable_loop();
    return;
  }
  if (battery::may_sleep()) {  // not on trial
    if (this->download_.active()) {
      const battery::Reason failed = this->download_.step();
      if (failed != battery::Reason::NONE) this->try_failed_(failed);
    }
    if (!this->download_.active() && !this->announce_) this->disable_loop();
    return;
  }
  if (!this->decided_) this->block_uploads_();
  const uint32_t now = millis();
  if (this->decided_ || now - this->last_test_ms_ < TEST_EVERY_MS) return;
  this->last_test_ms_ = now;
  this->test_wifi_();
  this->test_broker_();
  this->test_scale_();
  if (battery::judge(this->results_(), since_start_ms()) != battery::Verdict::ACCEPT) return;
  if (this->last_accept_ms_ != 0 && now - this->last_accept_ms_ < RETRY_MS) return;
  this->last_accept_ms_ = now | 1;
  if (this->decided_.exchange(true)) return;
  esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
  if (err != ESP_OK) {
    // Try again; if flash never takes it, the RTC watchdog brings the old image back.
    ESP_LOGE(TAG, "Could not accept the new firmware: %s", esp_err_to_name(err));
    this->decided_ = false;
    return;
  }
  ESP_LOGI(TAG, "New firmware %s accepted after %.1f s", battery::running_build(), since_start_ms() / 1000.0f);
  this->end_trial_(battery::Reason::NONE);
}

/**
 * An upload would overwrite the image we may have to go back to, and ESPHome
 * accepts the running one, tested or not, when it starts. Its uploads all take
 * this lock first and are refused as "busy" while we hold it. Not while the
 * fallback hotspot is up: ESPHome then stops trying the Wi-Fi network for as
 * long as the lock is held, so the test could never pass.
 */
void BatteryOta::block_uploads_() {
  if (wifi::global_wifi_component->is_ap_active()) {
    this->update_lock_.release();
  } else {
    this->update_lock_.try_acquire();
  }
}

void BatteryOta::test_wifi_() {
  auto *wifi = wifi::global_wifi_component;
  // Whatever this wake is for, and whatever turned it off.
  if (wifi->is_disabled()) wifi->enable();
  if (!this->wifi_ok_ && wifi->is_connected()) {
    this->wifi_ok_ = true;
    ESP_LOGI(TAG, "Self-test: Wi-Fi works");
  }
}

void BatteryOta::test_broker_() {
  if (this->broker_ok_) return;
  const uint32_t link = battery::mqtt_link().id(), now = millis();
  if (this->echo_waiting_) {
    switch (s_echo.poll(link, now)) {
      case battery::Echo::Result::HEARD:
        this->broker_ok_ = true;
        ESP_LOGI(TAG, "Self-test: the broker answers");
        break;
      case battery::Echo::Result::FAILED:
        this->echo_waiting_ = false;
        break;
      case battery::Echo::Result::WAITING:
        break;
    }
    return;
  }
  if (link == 0 || !battery::echo_sender() || (this->last_echo_ms_ != 0 && now - this->last_echo_ms_ < RETRY_MS)) return;
  this->last_echo_ms_ = now | 1;
  char token[battery::Echo::TOKEN_LEN + 1];
  s_echo.begin(link, esp_random(), now, ECHO_TIMEOUT_MS, token);
  this->echo_waiting_ = battery::echo_sender()(token);
}

void BatteryOta::heard(const char *data, size_t len) { s_echo.heard(data, len); }

void BatteryOta::test_scale_() {
  // The sensor has a state once all four cells have given a reading together.
  if (this->scale_ok_ || !this->scale_->has_state() || this->scale_->missing_mask() != 0) return;
  int32_t raw[quadhx::CH];
  for (int c = 0; c < quadhx::CH; c++) raw[c] = this->scale_->last_raw(c);
  if (!battery::scale_plausible(raw, quadhx::weighted(raw, this->scale_->trims()), this->cal_tare_(), this->cal_coef_(),
                             this->record_.was_calibrated()))
    return;
  this->scale_ok_ = true;
  ESP_LOGI(TAG, "Self-test: the scale works");
}

void BatteryOta::deadline_task(void *self) {
  auto *that = static_cast<BatteryOta *>(self);
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(250));
    // An upload over the hotspot (see block_uploads_()) makes ESPHome accept
    // this image untested. It can keep the main loop busy until the restart, so
    // the trial's end is noted here, or the app's send would be forgotten and
    // installed over what was uploaded.
    const bool accepted = image_state() == ESP_OTA_IMG_VALID;
    if (that->decided_) break;
    if (accepted) {
      if (that->decided_.exchange(true)) break;
      ESP_LOGW(TAG, "An upload has ended the trial of firmware %s", battery::running_build());
      that->end_trial_(battery::first_missing(that->results_()));
      break;
    }
    // Read once: the main loop may pass a test between the verdict and the reason.
    const battery::SelfTest results = that->results_();
    // ACCEPT is the main loop's to carry out.
    if (battery::judge(results, since_start_ms()) != battery::Verdict::GO_BACK) continue;
    if (!that->decided_.exchange(true)) that->go_back_(battery::first_missing(results));
    break;
  }
  vTaskDelete(nullptr);
}

/** Restarts into the previous image. Returns only if this one has to stay. */
void BatteryOta::go_back_(battery::Reason reason) {
  if (image_state() == ESP_OTA_IMG_VALID) {
    // An upload over the hotspot has just started: ESPHome has accepted this
    // image, and the one we would go back to is being overwritten.
    ESP_LOGE(TAG, "New firmware %s failed (%s), but an upload is replacing the old one: staying",
             battery::running_build(), battery::reason_str(reason));
    this->end_trial_(reason);
    return;
  }
  ESP_LOGE(TAG, "New firmware %s failed (%s): going back", battery::running_build(), battery::reason_str(reason));
  battery::OtaRecord r = this->record_;
  r.reason = reason;
  this->store_(r);
  vTaskDelay(pdMS_TO_TICKS(100));  // for the log
  esp_err_t err = esp_ota_mark_app_invalid_rollback_and_reboot();
  if (err != ESP_ERR_OTA_ROLLBACK_FAILED) {
    // Not marked, but still on trial: the bootloader goes back at any reset.
    ESP_LOGE(TAG, "Going back failed (%s): restarting", esp_err_to_name(err));
    esp_restart();
  }
  // No image that works in the other slot. This one is all the box has.
  ESP_LOGE(TAG, "There is no firmware to go back to: staying on this one");
  esp_ota_mark_app_valid_cancel_rollback();
  this->end_trial_(reason);
}

/** Accepted, but it keeps crashing: restarts into the previous image. Returns if there is none that works. */
void BatteryOta::undo_accepted_() {
  ESP_LOGE(TAG, "Firmware %s keeps crashing: going back", battery::running_build());
  vTaskDelay(pdMS_TO_TICKS(100));  // for the log
  esp_err_t err = esp_ota_mark_app_invalid_rollback_and_reboot();
  ESP_LOGE(TAG, "Going back failed (%s): staying on this one", esp_err_to_name(err));
  this->store_(battery::accepted(this->record_, battery::Reason::CRASH));
}

/** This image stays. */
void BatteryOta::end_trial_(battery::Reason reason) {
  this->store_(battery::accepted(this->record_, reason));
  set_rtc_watchdog(0);
  s_rtc_on_trial = false;
  this->announce_ = true;
  battery::on_trial() = false;
}

// ---------------------------------------------------------------- collecting an update

void BatteryOta::connected() {
  // A retained notice comes again with every connection; one that doesn't is
  // gone. A download goes on meanwhile, until the echo tells (check_held_()).
  if (!this->download_.active()) this->notice(nullptr, 0);
  this->notice_seen_ = false;
  // On trial nothing sleeps or installs, and the echo is the self-test's.
  if (battery::on_trial()) return;
  // Woken from sleep and in touch: whatever is wrong with this image, it can
  // be replaced. store_() writes only if that is new.
  if (esp_reset_reason() == ESP_RST_DEEPSLEEP) this->store_(battery::proven(this->record_));
  this->ask_for_echo_();
  this->notice_waiting_ = true;
}

void BatteryOta::ask_for_echo_() {
  char token[battery::Echo::TOKEN_LEN + 1];
  s_echo.begin(battery::mqtt_link().id(), esp_random(), millis(), NOTICE_WAIT_MS, token);
  if (battery::echo_sender()) battery::echo_sender()(token);
}

/** For a download under way: is its notice still there? Asks again until it knows; drops the download if not. */
battery::Held BatteryOta::check_held_() {
  const uint32_t link = battery::mqtt_link().id();
  const battery::Echo::Result echo = s_echo.poll(link, millis());
  const battery::Held held = battery::still_held(link != 0, this->notice_seen_, echo == battery::Echo::Result::HEARD);
  if (held == battery::Held::NO) {
    this->notice(nullptr, 0);
  } else if (held == battery::Held::UNKNOWN && link != 0 && echo == battery::Echo::Result::FAILED) {
    this->ask_for_echo_();
  }
  return held;
}

bool BatteryOta::notice_settled() {
  if (!this->notice_waiting_) return true;
  const battery::Echo::Result echo = s_echo.poll(battery::mqtt_link().id(), millis());
  if (echo == battery::Echo::Result::WAITING) return false;
  this->notice_waiting_ = false;
  // One kept for a download that has failed since.
  if (echo == battery::Echo::Result::HEARD && !this->notice_seen_) this->notice(nullptr, 0);
  return true;
}

void BatteryOta::notice(const char *data, size_t len) {
  this->notice_seen_ = true;
  battery::Notice n;
  if (len != 0) {
    json::parse_json(reinterpret_cast<const uint8_t *>(data), len, [&n](JsonObject root) {
      // A string field of another type reads as null.
      n = battery::make_notice(root["send"].as<const char *>(), root["fw"].as<const char *>(),
                            root["size"].is<uint32_t>() ? root["size"].as<uint32_t>() : 0, root["md5"].as<const char *>(),
                            root["code"].as<const char *>());
      return true;
    });
    if (!n.valid()) ESP_LOGW(TAG, "Ignoring an update notice that is not as agreed");
  }
  // Cancelled, or replaced by another.
  if (this->download_.active() && strcmp(n.send, this->notice_.send) != 0) {
    ESP_LOGI(TAG, "The update was withdrawn");
    this->drop_download_();
  }
  this->notice_ = n;
  this->decision_ = {};
  if (n.valid()) ESP_LOGI(TAG, "Pet Assistant holds firmware %s for this box (send %s)", n.fw, n.send);
}

Report BatteryOta::report() const {
  Report r;
  if (this->notice_.valid()) {
    battery::set_id(r.send, this->notice_.send);
    r.state = this->decision_.result;
    r.reason = this->decision_.reason;
  } else {
    battery::set_id(r.send, this->record_.send);
    r.state = this->record_.state;
    r.reason = this->record_.reason;
  }
  return r;
}

battery::Decision BatteryOta::decide_(battery::BoxState box) const {
  box.on_trial = battery::on_trial();
  box.updating = ota::UpdateLock::any_held();
  const bool tried = strcmp(this->tried_send_, this->notice_.send) == 0;
  return battery::decide(this->notice_, box,
                      battery::History{this->record_, battery::running_build(), esp_ota_get_running_partition()->size,
                                    tried ? this->tried_ : battery::Reason::NONE});
}

bool BatteryOta::battery_decides(battery::BoxState box) const {
  box.battery_pct = 100.0f;
  box.battery_v = 4.2f;
  return !this->download_.active() && this->decide_(box).action == battery::Action::INSTALL;
}

bool BatteryOta::collect(const battery::BoxState &box, bool may_start) {
  if (this->download_.active()) {
    if (box.visit_open || !box.near_empty) {
      ESP_LOGI(TAG, "Something is on the scale: leaving the download for the next wake");
      this->drop_download_();
    } else {
      const battery::Held held = this->check_held_();
      if (held == battery::Held::YES && this->download_.complete()) {
        this->install_();  // returns only if that failed
      } else if (held == battery::Held::UNKNOWN && this->download_.complete()) {
        if (this->unsettled_since_ms_ == 0) {
          this->unsettled_since_ms_ = millis() | 1;
        } else if (millis() - this->unsettled_since_ms_ >= SETTLE_LIMIT_MS) {
          ESP_LOGW(TAG, "Can't tell if the update is still wanted: leaving it for the next wake");
          this->drop_download_();
        }
      } else {
        this->unsettled_since_ms_ = 0;
      }
    }
  } else if (!this->notice_settled()) {
    return false;
  }
  if (!this->download_.active()) {
    this->decision_ = this->decide_(box);
    if (this->decision_.action == battery::Action::INSTALL && may_start) this->start_download_();
  }
  const Report now = this->report();
  if (!(now == this->told_) &&
      battery::report_due(now.state, strcmp(now.send, this->told_.send) != 0, millis(), this->told_ms_)) {
    this->told_ = now;
    this->told_ms_ = millis() | 1;
    this->report_trigger_.trigger();
  }
  return this->download_.active();
}

void BatteryOta::start_download_() {
  battery::set_id(this->tried_send_, this->notice_.send);
  this->tried_ = battery::Reason::DOWNLOAD;
  this->before_try_ = this->record_;
  // Counted before anything can go wrong. A try that can't be counted isn't made.
  if (!this->store_(battery::try_started(this->record_, this->notice_))) {
    this->try_failed_(battery::Reason::DOWNLOAD);
    return;
  }
  ESP_LOGI(TAG, "Collecting firmware %s, try %u of %u", this->notice_.fw, this->record_.tries, battery::MAX_TRIES);
  std::string url = this->app_url_;
  url += "/api/firmware/";
  url += this->notice_.code;
  this->unsettled_since_ms_ = 0;
  this->download_.start(this->http_, std::move(url), this->notice_.size);
  this->enable_loop();
}

/** Stopped for a reason that isn't the download's fault: the try doesn't count, but there is no other on this wake. */
void BatteryOta::drop_download_() {
  this->download_.stop();
  this->tried_ = battery::Reason::BUSY;
  battery::OtaRecord r = this->before_try_;
  r.flags = this->record_.flags;
  this->store_(r);
}

void BatteryOta::try_failed_(battery::Reason reason) {
  ESP_LOGW(TAG, "Update not installed (%s), try %u of %u", battery::reason_str(reason), this->record_.tries,
           battery::MAX_TRIES);
  this->tried_ = reason;
  this->store_(battery::try_failed(this->record_, reason));
}

void BatteryOta::install_() {
  // From here the next start finds out from the boot slot how far this got.
  if (!this->store_(battery::installing(this->record_, this->notice_.send, this->notice_.fw))) {
    this->download_.stop();
    this->try_failed_(battery::Reason::DOWNLOAD);
    return;
  }
  const battery::Reason failed = this->download_.finish(this->notice_);
  if (failed != battery::Reason::NONE) {
    this->try_failed_(failed);
    return;
  }
  ESP_LOGI(TAG, "Restarting into firmware %s", this->notice_.fw);
  App.safe_reboot();  // a real reset: a wake from deep sleep would start this image again
}

void BatteryOta::dump_config() {
  const battery::OtaRecord &r = this->record_;
  const char *result = battery::result_str(r.state), *reason = battery::reason_str(r.reason);
  ESP_LOGCONFIG(TAG,
                "Battery box updates:\n"
                "  Running: %s%s\n"
                "  Last update: %s, send %s, %s, reason %s",
                battery::running_build(), battery::on_trial() ? " (on trial)" : "", r.build[0] ? r.build : "none",
                r.send[0] ? r.send : "none", result ? result : "no result", reason ? reason : "none");
}

}  // namespace esphome::battery_ota

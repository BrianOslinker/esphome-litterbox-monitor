#include "box2_ota.h"

#include <cinttypes>

#include <esp_app_desc.h>
#include <esp_idf_version.h>
#include <esp_ota_ops.h>
#include <esp_random.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <hal/wdt_hal.h>
#include <nvs.h>
#include <sdkconfig.h>
#include <soc/rtc.h>

#include "esphome/components/wifi/wifi_component.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#include "box2_power.h"  // the broker echo, running_build()

#ifndef USE_OTA_ROLLBACK
#error "box2_ota: USE_OTA_ROLLBACK is not defined, so ESPHome would accept a new firmware at once"
#endif
#if !defined(CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE) || !defined(CONFIG_BOOTLOADER_WDT_DISABLE_IN_USER_CODE)
#error "box2_ota: the bootloader options for undoing a bad update are not in sdkconfig"
#endif
#if !defined(CONFIG_ESP_TASK_WDT_INIT) || !defined(CONFIG_ESP_TASK_WDT_PANIC) || !defined(USE_ESP32_TASK_WDT)
#error "box2_ota: a hang must reset the chip, so the task watchdog has to stay on"
#endif
#if ESP_IDF_VERSION != ESP_IDF_VERSION_VAL(6, 1, 1)
#error "box2_ota was checked against ESP-IDF 6.1.1 (bootloader_utility.c, esp_ota_ops.c, startup_funcs.c)"
#endif

namespace esphome::box2_ota {

static const char *const TAG = "box2_ota";

// A namespace of its own: ESPHome erases its own one when it can't read it.
static const char *const NVS_NAMESPACE = "box2_ota";
static const char *const NVS_KEY = "record";

static const uint32_t TEST_EVERY_MS = 50;
static const uint32_t RETRY_MS = 1000;
static const uint32_t CALIBRATION_EVERY_MS = 1000;
static const uint32_t ECHO_TIMEOUT_MS = 15000;
// How long after the deadline the RTC watchdog resets the chip: going back
// first checks the other image and writes to flash, a second or two.
static const uint32_t BACKSTOP_MS = box2::SELF_TEST_LIMIT_MS + 30000;
static const uint32_t DEADLINE_STACK = 8192;  // it verifies an app image, as the main loop does elsewhere

// Kept through deep sleep, false after any other reset: lets a wake skip
// reading the image state from flash.
RTC_DATA_ATTR static bool s_rtc_on_trial = false;

// Our own waiter: box2::echo() belongs to the visit store's task.
static box2::Echo s_echo;

/** The RTC watchdog resets the whole chip after `ms`; 0 turns it off. */
static void set_rtc_watchdog(uint32_t ms) {
  wdt_hal_context_t wdt;
  wdt_hal_init(&wdt, WDT_RWDT, 0, false);  // also stops the bootloader's
  if (ms == 0) return;
  uint32_t ticks = static_cast<uint32_t>(static_cast<uint64_t>(ms) * rtc_clk_slow_freq_get_hz() / 1000);
  wdt_hal_write_protect_disable(&wdt);
  wdt_hal_config_stage(&wdt, WDT_STAGE0, ticks, WDT_STAGE_ACTION_RESET_RTC);
  wdt_hal_enable(&wdt);
  wdt_hal_write_protect_enable(&wdt);
}

static esp_ota_img_states_t image_state() {
  esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
  esp_ota_get_state_partition(esp_ota_get_running_partition(), &state);
  return state;
}

static uint32_t since_start_ms() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }

void Box2Ota::start() {
  const bool woke = esp_reset_reason() == ESP_RST_DEEPSLEEP;
  if (woke && !s_rtc_on_trial) {
    set_rtc_watchdog(0);
    return;
  }
  // NEW: a bootloader without undo started it. We can still go back ourselves,
  // though not if this image dies before it gets here.
  const esp_ota_img_states_t state = image_state();
  const bool trial = state == ESP_OTA_IMG_PENDING_VERIFY || state == ESP_OTA_IMG_NEW;
  const bool aborted = state == ESP_OTA_IMG_ABORTED || state == ESP_OTA_IMG_INVALID;
  const box2::Image image = trial     ? box2::Image::TRIAL
                            : aborted ? box2::Image::ABORTED
                                      : box2::Image::SETTLED;
  set_rtc_watchdog(trial ? BACKSTOP_MS : 0);
  box2::on_trial() = trial;
  s_rtc_on_trial = trial;

  this->load_();
  box2::OtaRecord r = this->record_;
  const box2::Start next = box2::on_start(r, box2::running_build(), image, woke);
  this->store_(r);
  if (!trial) return;

  this->update_lock_.try_acquire();  // see block_uploads_()
  ESP_LOGW(TAG, "New firmware %s on trial: Wi-Fi, broker and scale have to work within %" PRIu32 " s",
           box2::running_build(), box2::SELF_TEST_LIMIT_MS / 1000);
  if (state == ESP_OTA_IMG_NEW)
    ESP_LOGW(TAG, "This box's bootloader can't undo an update. Flash it once over USB to replace the bootloader");
  if (next == box2::Start::GO_BACK) {
    this->decided_ = true;
    this->go_back_(r.reason);
    return;
  }
  // Above the main loop's priority (1), on either core.
  if (xTaskCreate(deadline_task, "box2_trial", DEADLINE_STACK, this, 5, nullptr) != pdPASS)
    ESP_LOGE(TAG, "No memory for the deadline task: only the RTC watchdog ends a failed trial");
}

void Box2Ota::load_() {
  if (this->loaded_) return;
  this->loaded_ = true;
  nvs_handle_t nvs;
  if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) return;  // nothing stored yet
  size_t len = sizeof(this->stored_.data);
  if (nvs_get_blob(nvs, NVS_KEY, this->stored_.data, &len) == ESP_OK) this->stored_.len = len;
  this->record_ = this->stored_.get();
  nvs_close(nvs);
}

bool Box2Ota::save(const box2::OtaRecord &record) {
  if (box2::on_trial()) {
    ESP_LOGE(TAG, "The update record can't be changed during a trial");
    return false;
  }
  return this->store_(record);
}

bool Box2Ota::store_(const box2::OtaRecord &record) {
  this->load_();
  this->record_ = record;
  box2::RecordBlob blob = this->stored_;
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

void Box2Ota::setup() {
  this->load_();
  // Full wakes only: an idle check never gets as far as setup().
  this->set_interval(CALIBRATION_EVERY_MS, [this]() { this->note_calibration_(); });
  if (box2::may_sleep() && !this->announce_) this->disable_loop();
}

/**
 * An accepted image keeps the record's "this box was calibrated" up to date, so
 * that the next one on trial can tell a calibration it lost from one that was
 * never there or that somebody reset. A new image on trial leaves it alone.
 */
void Box2Ota::note_calibration_() {
  if (box2::on_trial()) return;
  const bool now = box2::calibrated(this->cal_coef_());
  if (now == this->record_.was_calibrated()) return;
  box2::OtaRecord r = this->record_;
  r.set_calibrated(now);
  this->store_(r);
}

void Box2Ota::loop() {
  if (this->announce_.exchange(false)) {
    this->update_lock_.release();
    this->accepted_trigger_.trigger();
    this->disable_loop();
    return;
  }
  if (!this->decided_) this->block_uploads_();
  const uint32_t now = millis();
  if (this->decided_ || now - this->last_test_ms_ < TEST_EVERY_MS) return;
  this->last_test_ms_ = now;
  this->test_wifi_();
  this->test_broker_();
  this->test_scale_();
  if (box2::judge(this->results_(), since_start_ms()) != box2::Verdict::ACCEPT) return;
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
  ESP_LOGI(TAG, "New firmware %s accepted after %.1f s", box2::running_build(), since_start_ms() / 1000.0f);
  this->end_trial_(box2::Reason::NONE);
}

/**
 * An upload would overwrite the image we may have to go back to, and ESPHome
 * accepts the running one, tested or not, when it starts. Its uploads all take
 * this lock first and are refused as "busy" while we hold it. Not while the
 * fallback hotspot is up: ESPHome then stops trying the Wi-Fi network for as
 * long as the lock is held, so the test could never pass.
 */
void Box2Ota::block_uploads_() {
  if (wifi::global_wifi_component->is_ap_active()) {
    this->update_lock_.release();
  } else {
    this->update_lock_.try_acquire();
  }
}

void Box2Ota::test_wifi_() {
  auto *wifi = wifi::global_wifi_component;
  // Whatever this wake is for, and whatever turned it off.
  if (wifi->is_disabled()) wifi->enable();
  if (!this->wifi_ok_ && wifi->is_connected()) {
    this->wifi_ok_ = true;
    ESP_LOGI(TAG, "Self-test: Wi-Fi works");
  }
}

void Box2Ota::test_broker_() {
  if (this->broker_ok_) return;
  const uint32_t link = box2::mqtt_link().id(), now = millis();
  if (this->echo_waiting_) {
    switch (s_echo.poll(link, now)) {
      case box2::Echo::Result::HEARD:
        this->broker_ok_ = true;
        ESP_LOGI(TAG, "Self-test: the broker answers");
        break;
      case box2::Echo::Result::FAILED:
        this->echo_waiting_ = false;
        break;
      case box2::Echo::Result::WAITING:
        break;
    }
    return;
  }
  if (link == 0 || !box2::echo_sender() || (this->last_echo_ms_ != 0 && now - this->last_echo_ms_ < RETRY_MS)) return;
  this->last_echo_ms_ = now | 1;
  char token[box2::Echo::TOKEN_LEN + 1];
  s_echo.begin(link, esp_random(), now, ECHO_TIMEOUT_MS, token);
  this->echo_waiting_ = box2::echo_sender()(token);
}

void Box2Ota::heard(const char *data, size_t len) { s_echo.heard(data, len); }

void Box2Ota::test_scale_() {
  // The sensor has a state once all four cells have given a reading together.
  if (this->scale_ok_ || !this->scale_->has_state() || this->scale_->missing_mask() != 0) return;
  int32_t raw[quadhx::CH];
  for (int c = 0; c < quadhx::CH; c++) raw[c] = this->scale_->last_raw(c);
  if (!box2::scale_plausible(raw, quadhx::weighted(raw, this->scale_->trims()), this->cal_tare_(), this->cal_coef_(),
                             this->record_.was_calibrated()))
    return;
  this->scale_ok_ = true;
  ESP_LOGI(TAG, "Self-test: the scale works");
}

void Box2Ota::deadline_task(void *self) {
  auto *that = static_cast<Box2Ota *>(self);
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(250));
    // An upload over the hotspot (see block_uploads_()) makes ESPHome accept
    // this image untested. It keeps the main loop busy until the restart, so
    // the trial's end is noted here, or the app's send would be forgotten and
    // installed over what was uploaded.
    const bool accepted = image_state() == ESP_OTA_IMG_VALID;
    if (that->decided_) break;
    if (accepted) {
      if (that->decided_.exchange(true)) break;
      ESP_LOGW(TAG, "An upload has ended the trial of firmware %s", box2::running_build());
      that->end_trial_(box2::first_missing(that->results_()));
      break;
    }
    // Read once: the main loop may pass a test between the verdict and the reason.
    const box2::SelfTest results = that->results_();
    // ACCEPT is the main loop's to carry out.
    if (box2::judge(results, since_start_ms()) != box2::Verdict::GO_BACK) continue;
    if (!that->decided_.exchange(true)) that->go_back_(box2::first_missing(results));
    break;
  }
  vTaskDelete(nullptr);
}

/** Restarts into the previous image. Returns only if this one has to stay. */
void Box2Ota::go_back_(box2::Reason reason) {
  if (image_state() == ESP_OTA_IMG_VALID) {
    // An upload over the hotspot has just started: ESPHome has accepted this
    // image, and the one we would go back to is being overwritten.
    ESP_LOGE(TAG, "New firmware %s failed (%s), but an upload is replacing the old one: staying",
             box2::running_build(), box2::reason_str(reason));
    this->end_trial_(reason);
    return;
  }
  ESP_LOGE(TAG, "New firmware %s failed (%s): going back", box2::running_build(), box2::reason_str(reason));
  box2::OtaRecord r = this->record_;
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

/** This image stays. */
void Box2Ota::end_trial_(box2::Reason reason) {
  this->store_(box2::accepted(this->record_, reason));
  set_rtc_watchdog(0);
  s_rtc_on_trial = false;
  this->announce_ = true;
  box2::on_trial() = false;
}

void Box2Ota::dump_config() {
  const box2::OtaRecord &r = this->record_;
  const char *result = box2::result_str(r.state), *reason = box2::reason_str(r.reason);
  ESP_LOGCONFIG(TAG,
                "Box 2 updates:\n"
                "  Running: %s%s\n"
                "  Last update: %s, send %s, %s, reason %s",
                box2::running_build(), box2::on_trial() ? " (on trial)" : "", r.build[0] ? r.build : "none",
                r.send[0] ? r.send : "none", result ? result : "no result", reason ? reason : "none");
}

}  // namespace esphome::box2_ota

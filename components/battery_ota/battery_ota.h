#pragma once
// Battery box: collects firmware updates from the app; a new firmware then proves
// itself or the previous one comes back.
//
// Collecting: the app leaves a retained notice on cmd/firmware. Once a wake has
// nothing else left to do, collect() decides, downloads the file (download.h)
// and restarts into it. One try a wake, three a send.
//
// Proving:
// start() runs before anything else in the boot. On trial, three things then
// watch over it, each covering for the one before:
// - loop() tests Wi-Fi, the broker and the scale, and accepts the image once
//   all three have worked and it has run for a minute;
// - a task of its own goes back when that hasn't happened after 3 minutes,
//   however slow or stuck the main loop is;
// - the RTC watchdog, which needs no software, resets the chip half a minute
//   later. Any reset on trial makes the bootloader start the previous image.
// Accepted, it is on probation until it has slept, woken and reached the broker:
// start() counts its crashes, and goes back at the third.
// The decisions and the flash record are in battery_ota_logic.h.

#include <atomic>
#include <cstdint>

#include "esphome/components/http_request/http_request.h"
#include "esphome/components/ota/ota_backend.h"
#include "esphome/components/quad_hx711/quad_hx711.h"
#include "esphome/core/automation.h"
#include "esphome/core/component.h"

#include "battery_ota_logic.h"
#include "download.h"

namespace esphome::battery_ota {

/** What the check-in says about updates. */
struct Report {
  char send[9] = {};
  battery::OtaState state = battery::OtaState::NONE;
  battery::Reason reason = battery::Reason::NONE;

  const char *send_or_null() const { return this->send[0] ? this->send : nullptr; }
  bool operator==(const Report &o) const {
    return strcmp(this->send, o.send) == 0 && this->state == o.state && this->reason == o.reason;
  }
};

class BatteryOta : public Component {
 public:
  void set_scale(quad_hx711::QuadHX711Sensor *scale) { this->scale_ = scale; }
  void set_calibration_tare(float (*f)()) { this->cal_tare_ = f; }
  void set_calibration_coefficient(float (*f)()) { this->cal_coef_ = f; }
  void set_http(http_request::HttpRequestComponent *http) { this->http_ = http; }
  /** The app's address, without a slash at the end. */
  void set_app_url(const char *url) { this->app_url_ = url; }
  Trigger<> *get_accepted_trigger() { return &this->accepted_trigger_; }
  Trigger<> *get_report_trigger() { return &this->report_trigger_; }

  /**
   * First thing in on_boot (priority 1000), before the wake check: is this
   * image on trial? Costs an ordinary wake nothing but turning the bootloader's
   * watchdog off.
   */
  void start();

  /** What the check-in reports: about the app's notice if there is one, else the last update. */
  Report report() const;
  /** A check-in with this report has gone out, for whatever reason. */
  void told(const Report &report) { this->told_ = report; }
  /** The running firmware was sent by the app, not uploaded by hand. */
  bool from_app() const { return this->record_.send[0] != '\0'; }

  /** The MQTT connection is up, its subscriptions and the stats are sent. */
  void connected();
  /** A message on cmd/firmware. */
  void notice(const char *data, size_t len);
  /**
   * The notice is in, or there is none. Told apart by an echo: the broker sends
   * a retained notice when it takes the subscription, before it gets to the
   * token published after that. Without an echo, 2 s after connecting.
   */
  bool notice_settled();
  /**
   * Once a second on full wakes. Decides about the notice, and installs it when
   * that is possible and `may_start` (nothing else is left to do on this wake).
   * True while it is downloading: stay awake. on_trial and updating are filled in here.
   */
  bool collect(const battery::BoxState &box, bool may_start);
  /** Only the battery is left to decide on: worth a fresh reading. */
  bool battery_decides(battery::BoxState box) const;

  /** A message on the echo topic. */
  void heard(const char *data, size_t len);

  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::DATA; }

 protected:
  void load_();
  /** Writes to flash only if the record changed. Not from the main loop on trial: the deadline task writes it too. */
  bool store_(const battery::OtaRecord &record);
  void note_calibration_();
  void block_uploads_();
  void test_wifi_();
  void test_broker_();
  void test_scale_();
  battery::SelfTest results_() const { return {this->wifi_ok_, this->broker_ok_, this->scale_ok_}; }
  void go_back_(battery::Reason reason);
  void undo_accepted_();
  void end_trial_(battery::Reason reason);
  static void deadline_task(void *self);
  battery::Decision decide_(battery::BoxState box) const;
  void ask_for_echo_();
  battery::Held check_held_();
  void start_download_();
  void drop_download_();
  void try_failed_(battery::Reason reason);
  void install_();

  quad_hx711::QuadHX711Sensor *scale_{nullptr};
  float (*cal_tare_)(){nullptr};
  float (*cal_coef_)(){nullptr};
  Trigger<> accepted_trigger_;
  Trigger<> report_trigger_;
  http_request::HttpRequestComponent *http_{nullptr};
  const char *app_url_{nullptr};

  battery::OtaRecord record_;
  battery::RecordBlob stored_;  // as it is in flash
  bool loaded_{false};

  ota::UpdateLock update_lock_;  // held on trial: no uploads; main loop only

  // Set by the main loop, read by the deadline task.
  std::atomic<bool> wifi_ok_{false}, broker_ok_{false}, scale_ok_{false};
  // Whoever sets this first, the main loop or the deadline task, ends the trial.
  std::atomic<bool> decided_{false};
  // The trial ended with this image staying: tell the YAML from the main loop.
  std::atomic<bool> announce_{false};
  uint32_t last_test_ms_{0};
  uint32_t last_accept_ms_{0};
  uint32_t last_echo_ms_{0};
  bool echo_waiting_{false};

  // Collecting an update; main loop only.
  battery::Notice notice_;
  battery::Decision decision_{};  // about notice_
  Report told_;                // the last report that went out
  uint32_t told_ms_{0};        // millis() of the last one sent for a change; 0 = none on this wake
  Download download_;
  battery::OtaRecord before_try_;
  char tried_send_[9]{};  // the send that had its try on this wake ...
  battery::Reason tried_{battery::Reason::NONE};  // ... and what came of it
  bool notice_waiting_{false};
  bool notice_seen_{false};         // on this connection
  uint32_t unsettled_since_ms_{0};  // downloaded, but the notice may be gone; 0 = not so
};

}  // namespace esphome::battery_ota

#pragma once
// Box 2: a new firmware proves itself or the previous one comes back.
//
// start() runs before anything else in the boot. On trial, three things then
// watch over it, each covering for the one before:
// - loop() tests Wi-Fi, the broker and the scale, and accepts the image once
//   all three have worked;
// - a task of its own goes back when that hasn't happened after 3 minutes,
//   however slow or stuck the main loop is;
// - the RTC watchdog, which needs no software, resets the chip half a minute
//   later. Any reset on trial makes the bootloader start the previous image.
// The decisions and the flash record are in box2_ota_logic.h.

#include <atomic>
#include <cstdint>

#include "esphome/components/ota/ota_backend.h"
#include "esphome/components/quad_hx711/quad_hx711.h"
#include "esphome/core/automation.h"
#include "esphome/core/component.h"

#include "box2_ota_logic.h"

namespace esphome::box2_ota {

class Box2Ota : public Component {
 public:
  void set_scale(quad_hx711::QuadHX711Sensor *scale) { this->scale_ = scale; }
  void set_calibration_tare(float (*f)()) { this->cal_tare_ = f; }
  void set_calibration_coefficient(float (*f)()) { this->cal_coef_ = f; }
  Trigger<> *get_accepted_trigger() { return &this->accepted_trigger_; }

  /**
   * First thing in on_boot (priority 1000), before the wake check: is this
   * image on trial? Costs an ordinary wake nothing but turning the bootloader's
   * watchdog off.
   */
  void start();

  /** The last update: what the check-in reports. */
  const box2::OtaRecord &record() const { return this->record_; }
  /**
   * Stores the record; writes to flash only if it changed. Refused on trial,
   * when the record is the trial's (the deadline task writes it too). Start
   * from record(), so that what else is in it is kept.
   */
  bool save(const box2::OtaRecord &record);

  /** A message on the echo topic. */
  void heard(const char *data, size_t len);

  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::DATA; }

 protected:
  void load_();
  bool store_(const box2::OtaRecord &record);
  void note_calibration_();
  void block_uploads_();
  void test_wifi_();
  void test_broker_();
  void test_scale_();
  box2::SelfTest results_() const { return {this->wifi_ok_, this->broker_ok_, this->scale_ok_}; }
  void go_back_(box2::Reason reason);
  void end_trial_(box2::Reason reason);
  static void deadline_task(void *self);

  quad_hx711::QuadHX711Sensor *scale_{nullptr};
  float (*cal_tare_)(){nullptr};
  float (*cal_coef_)(){nullptr};
  Trigger<> accepted_trigger_;

  box2::OtaRecord record_;
  box2::RecordBlob stored_;  // as it is in flash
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
};

}  // namespace esphome::box2_ota

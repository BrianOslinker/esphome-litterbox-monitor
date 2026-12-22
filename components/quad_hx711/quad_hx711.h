#pragma once
// ESPHome sensor: four HX711s (one per load cell, shared PD_SCK) read as one
// scale. The main state is the trimmed sum of the four in counts, a drop-in
// for the `hx711` platform: the calibration (tare, coefficient) and everything
// after it stay as they are. Optional per-cell sensors and a calibration
// snapshot (mean counts per cell over N samples) for tools/quad_cal_fit.py.

#include <string>

#include "esphome/components/sensor/sensor.h"
#include "esphome/core/automation.h"
#include "esphome/core/component.h"

#include "quad_hx711_core.h"

namespace esphome::quad_hx711 {

using quadhx::CH;

class QuadHX711Sensor : public sensor::Sensor, public PollingComponent {
 public:
  void set_sck_pin(int pin) { this->pins_.sck = static_cast<gpio_num_t>(pin); }
  void set_dout_pin(int c, int pin) { this->pins_.dout[c] = static_cast<gpio_num_t>(pin); }
  void set_channel_sensor(int c, sensor::Sensor *s) { this->channel_[c] = s; }
  /** Cell c's multiplier (from tools/quad_cal_fit.py). Recalibrate after changing it. */
  void set_trim(int c, float trim);
  float get_trim(int c) const { return this->trim_[c]; }
  const float *trims() const { return this->trim_; }
  const quadhx::Pins &pins() const { return this->pins_; }

  /** Average the next `samples` good readings per cell, with `weight_g` on the scale, and report them. */
  void start_snapshot(uint16_t samples, float weight_g);
  bool snapshot_running() const { return this->snap_left_ > 0; }
  /** Snapshots finished since boot, and the last one's QUADCAL line. */
  uint32_t snapshot_count() const { return this->snap_count_; }
  const std::string &snapshot_line() const { return this->snap_line_; }
  /** Bit c set while cell c gives no usable reading (for over a second). */
  uint8_t missing_mask() const { return this->missing_; }
  Trigger<std::string> *get_snapshot_trigger() { return &this->snapshot_trigger_; }

  /** Last good counts per cell. */
  int32_t last_raw(int c) const { return this->last_[c]; }
  uint32_t late_count(int c) const { return this->late_[c]; }

  void setup() override;
  void update() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::DATA; }

 protected:
  void finish_snapshot_();

  quadhx::Pins pins_{GPIO_NUM_NC, {GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC}};
  float trim_[CH]{1.0f, 1.0f, 1.0f, 1.0f};
  sensor::Sensor *channel_[CH]{nullptr, nullptr, nullptr, nullptr};
  int32_t last_[CH]{0, 0, 0, 0};

  // A reading is due (update() asked) and not taken yet; since when.
  bool due_{false};
  uint32_t due_ms_{0};
  uint32_t last_wait_log_ms_{0};
  uint8_t missing_{0};

  // Counters for the bench (also in the log every minute when non-zero).
  uint32_t samples_{0};
  uint32_t late_[CH]{0, 0, 0, 0};
  uint32_t late_samples_{0};
  uint32_t skipped_{0};  // update() came round again before the last one was read
  uint32_t last_stats_ms_{0};

  // Snapshot
  uint16_t snap_left_{0};
  uint16_t snap_n_{0};
  float snap_weight_g_{0.0f};
  double snap_sum_[CH]{};
  double snap_sq_[CH]{};
  uint32_t snap_count_{0};
  std::string snap_line_;
  Trigger<std::string> snapshot_trigger_;
};

}  // namespace esphome::quad_hx711

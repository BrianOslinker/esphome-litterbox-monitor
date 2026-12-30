#pragma once
// An ordinary ESPHome sensor of raw counts as a one-cell ScaleSource.

#include <cmath>

#include "esphome/components/sensor/sensor.h"
#include "esphome/core/component.h"
#include "esphome/core/hal.h"
#include "scale_source.h"

namespace esphome::scale_source {

class SensorScale : public Component, public ScaleSource {
 public:
  void set_sensor(sensor::Sensor *sensor) { this->sensor_ = sensor; }

  void setup() override {
    // Raw: before any filter the config puts on the sensor.
    this->sensor_->add_on_raw_state_callback([this](float counts) {
      if (std::isnan(counts)) return;
      this->counts_ = counts;
      this->at_ms_ = millis();
      this->read_ = true;
      this->math_.add(counts, this->at_ms_);
    });
  }
  void loop() override {
    Capture done;
    if (!this->math_.poll(millis(), &done)) return;
    this->last_ = done;
    this->done_ = true;
  }

  uint8_t cells() const override { return 1; }
  void start_capture(uint32_t ms) override { this->math_.start(millis(), ms); }
  bool capture(Capture *out) const override {
    if (this->done_) *out = this->last_;
    return this->done_;
  }
  bool measuring() const override { return this->math_.running(); }
  float live() const override { return this->read_ && millis() - this->at_ms_ <= 1000 ? this->counts_ : NAN; }
  uint8_t missing_mask() const override { return std::isnan(this->live()) ? 1 : 0; }

 protected:
  sensor::Sensor *sensor_{nullptr};
  CaptureMath math_;
  Capture last_{};
  float counts_{0};
  uint32_t at_ms_{0};
  bool read_{false}, done_{false};
};

}  // namespace esphome::scale_source

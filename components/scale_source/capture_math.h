#pragma once
// A few seconds of raw counts into a mean and a spread. Free of ESPHome, so it runs on the
// Mac (tools/scale_source_test). Times are millis(), which wraps.

#include <cmath>
#include <cstdint>

namespace esphome::scale_source {

/** A finished capture, one entry per cell. Not `ok`: the rest but `id` and `n` means nothing. */
struct Capture {
  uint32_t id;  // 1, 2, ... by start
  uint16_t n;
  bool ok;
  float mean[4], sd[4];  // counts
};

class CaptureMath {
 public:
  /** Also during one: that one is forgotten. */
  void start(uint32_t now_ms, uint32_t ms) {
    this->running_ = true;
    this->failed_ = false;
    this->id_++;
    this->start_ms_ = now_ms;
    this->ms_ = ms;
    this->last_ = 0;
    this->n_ = 0;
    this->mean_ = this->squares_ = 0;
  }

  void add(float counts, uint32_t now_ms) {
    const uint32_t at = now_ms - this->start_ms_;
    if (!this->running_ || at >= this->ms_) return;
    // The ends of a 24-bit converter's range: the real value is somewhere beyond.
    if (at - this->last_ > GAP_MS || counts >= 8388607.0f || counts <= -8388608.0f) this->failed_ = true;
    this->last_ = at;
    // Welford: the sum of squares of 24-bit counts doesn't fit.
    this->n_++;
    const double off = counts - this->mean_;
    this->mean_ += off / this->n_;
    this->squares_ += off * (counts - this->mean_);
  }

  /** True once per start: finished, or failed with ok = false. */
  bool poll(uint32_t now_ms, Capture *out) {
    if (!this->running_) return false;
    const uint32_t at = now_ms - this->start_ms_;
    const uint32_t end = at < this->ms_ ? at : this->ms_;
    if (end - this->last_ > GAP_MS) this->failed_ = true;
    if (!this->failed_ && at < this->ms_) return false;
    this->running_ = false;
    *out = Capture{};
    out->id = this->id_;
    out->n = this->n_;
    out->ok = !this->failed_ && this->n_ >= 2;
    out->mean[0] = out->ok ? static_cast<float>(this->mean_) : NAN;
    out->sd[0] = out->ok ? static_cast<float>(std::sqrt(this->squares_ / (this->n_ - 1))) : NAN;
    return true;
  }

  bool running() const { return this->running_; }

 private:
  static const uint32_t GAP_MS = 1000;
  bool running_{false}, failed_{false};
  uint32_t id_{0}, start_ms_{0}, ms_{0};
  uint32_t last_{0};  // of the last reading, ms after the start
  uint16_t n_{0};
  double mean_{0}, squares_{0};
};

}  // namespace esphome::scale_source

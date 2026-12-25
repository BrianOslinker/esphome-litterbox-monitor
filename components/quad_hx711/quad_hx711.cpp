#include "quad_hx711.h"

#include <cinttypes>
#include <cmath>
#include <cstdio>

#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace esphome::quad_hx711 {

static const char *const TAG = "quad_hx711";

// A chip that hasn't had a conversion ready for this long is missing (at
// 10 SPS a conversion is 100 ms; after power-up the first takes ~400 ms).
static const uint32_t MISSING_MS = 1000;

void QuadHX711Sensor::setup() {
  // PD_SCK low: powered up. On the battery box the wake check has usually done this
  // already, and the chips must not be power-cycled again here.
  quadhx::configure(this->pins_, false);
}

void QuadHX711Sensor::set_trim(int c, float trim) {
  if (c < 0 || c >= CH || !std::isfinite(trim)) return;
  if (trim != this->trim_[c])
    ESP_LOGI(TAG, "Cell %d trim %.4f -> %.4f: calibrate the scale again (tare + known weight)", c + 1,
             this->trim_[c], trim);
  this->trim_[c] = trim;
}

void QuadHX711Sensor::update() {
  if (this->due_) {
    this->skipped_++;
    return;
  }
  this->due_ = true;
  this->due_ms_ = millis();
}

void QuadHX711Sensor::loop() {
  uint32_t now = millis();
  if (now - this->last_stats_ms_ >= 60000) {
    this->last_stats_ms_ = now;
    if (this->late_samples_ || this->skipped_)
      ESP_LOGI(TAG, "%" PRIu32 " samples, %" PRIu32 " discarded (late per cell %" PRIu32 "/%" PRIu32 "/%" PRIu32
                    "/%" PRIu32 "), %" PRIu32 " polls skipped",
               this->samples_, this->late_samples_, this->late_[0], this->late_[1], this->late_[2], this->late_[3],
               this->skipped_);
  }
  if (!this->due_) return;

  uint8_t ready = quadhx::ready_mask(this->pins_);
  if (ready != quadhx::ALL) {
    if (now - this->due_ms_ > MISSING_MS) this->missing_ = quadhx::ALL & ~ready;
    if (now - this->due_ms_ > MISSING_MS && now - this->last_wait_log_ms_ > 10000) {
      this->last_wait_log_ms_ = now;
      char cells[16];
      char *p = cells;
      for (int c = 0; c < CH; c++)
        if (!(ready & (1u << c))) p += snprintf(p, cells + sizeof(cells) - p, "%s%d", p == cells ? "" : ",", c + 1);
      ESP_LOGW(TAG, "No reading from cell %s for %" PRIu32 " ms (wiring?)", cells, now - this->due_ms_);
      this->status_set_warning();
    }
    return;
  }

  int32_t raw[CH];
  uint8_t late = 0;
  if (quadhx::read(this->pins_, raw, &late) != quadhx::Read::OK) {
    // A conversion finished mid-read, or a DOUT is stuck low: drop the sample
    // and take the next one (due_ stays set).
    this->late_samples_++;
    for (int c = 0; c < CH; c++)
      if (late & (1u << c)) this->late_[c]++;
    if (now - this->due_ms_ > MISSING_MS) this->missing_ = late;
    ESP_LOGV(TAG, "Sample discarded, DOUT low after the read on mask 0x%X", late);
    if (now - this->due_ms_ > MISSING_MS && now - this->last_wait_log_ms_ > 10000) {
      this->last_wait_log_ms_ = now;
      ESP_LOGW(TAG, "DOUT stays low after every read (cells mask 0x%X): loose or shorted wire?", late);
      this->status_set_warning();
    }
    return;
  }
  this->due_ = false;
  this->samples_++;
  this->missing_ = 0;
  this->status_clear_warning();
  for (int c = 0; c < CH; c++) this->last_[c] = raw[c];

  if (this->snap_left_ > 0) {
    for (int c = 0; c < CH; c++) {
      this->snap_sum_[c] += raw[c];
      this->snap_sq_[c] += static_cast<double>(raw[c]) * raw[c];
    }
    if (--this->snap_left_ == 0) this->finish_snapshot_();
  }

  for (int c = 0; c < CH; c++)
    if (this->channel_[c] != nullptr) this->channel_[c]->publish_state(raw[c]);
  this->publish_state(quadhx::weighted(raw, this->trim_));
}

void QuadHX711Sensor::start_snapshot(uint16_t samples, float weight_g) {
  if (samples < 1) samples = 1;
  for (int c = 0; c < CH; c++) this->snap_sum_[c] = this->snap_sq_[c] = 0.0;
  this->snap_n_ = this->snap_left_ = samples;
  this->snap_weight_g_ = weight_g;
  ESP_LOGI(TAG, "Snapshot: %u samples with %.1f g on the scale", samples, weight_g);
}

void QuadHX711Sensor::finish_snapshot_() {
  double mean[CH], sd[CH];
  for (int c = 0; c < CH; c++) {
    mean[c] = this->snap_sum_[c] / this->snap_n_;
    double var = this->snap_sq_[c] / this->snap_n_ - mean[c] * mean[c];
    sd[c] = var > 0.0 ? std::sqrt(var) : 0.0;
  }
  // One line tools/quad_cal_fit.py reads (from the log, or pasted from the
  // text sensor). Keep the format in step with the script.
  char buf[200];
  snprintf(buf, sizeof(buf), "QUADCAL w=%.1f n=%u c=%.1f,%.1f,%.1f,%.1f sd=%.1f,%.1f,%.1f,%.1f", this->snap_weight_g_,
           this->snap_n_, mean[0], mean[1], mean[2], mean[3], sd[0], sd[1], sd[2], sd[3]);
  ESP_LOGI(TAG, "%s", buf);
  this->snap_line_ = buf;
  this->snap_count_++;
  this->snapshot_trigger_.trigger(std::string(buf));
}

void QuadHX711Sensor::dump_config() {
  LOG_SENSOR("", "Quad HX711", this);
  ESP_LOGCONFIG(TAG,
                "  PD_SCK: GPIO%d\n"
                "  DOUT: GPIO%d, GPIO%d, GPIO%d, GPIO%d\n"
                "  Trims: %.4f, %.4f, %.4f, %.4f",
                this->pins_.sck, this->pins_.dout[0], this->pins_.dout[1], this->pins_.dout[2], this->pins_.dout[3],
                this->trim_[0], this->trim_[1], this->trim_[2], this->trim_[3]);
  LOG_UPDATE_INTERVAL(this);
}

}  // namespace esphome::quad_hx711

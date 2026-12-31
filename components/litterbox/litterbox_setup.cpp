#include "litterbox.h"

#include <cmath>

#include "esphome/core/log.h"

// Setting the box up. The rules are in box_setup.h.

namespace esphome::litterbox {

static const char *const TAG = "litterbox.setup";

static constexpr uint32_t FINISH_WAIT_MS = 10 * 1000;
static constexpr uint32_t END_WAIT_MS = 60 * 1000;

HoldAnswer Litterbox::setup_start() {
  this->hold_answer_ = HoldAnswer::OK;
  if (this->hold_.on) {
    this->hold_.touched_ms = millis();
    return this->hold_answer_;
  }
  if (!this->calibration().valid()) {
    // Nothing it recorded means anything, and the totals can't be judged before
    // the calibration.
    this->weighed_ = true;
    this->totals_.value.in_doubt = 0;
    if (this->open_) this->drop_event_();
  }
  // A cat that digs from the moment the box is back keeps the tracker at "away".
  const bool box_off = get_box_monitor().absent() && !this->occupied_;
  // A cat that left a moment ago is still in the event; continues_: counted, its waste not yet.
  if (box_off) this->start_without_box_();
  const bool visit = this->open_ && (!box_off || get_analyzer().cat_seen() || this->continues_);
  if (!this->weighed_ || visit) {
    ESP_LOGW(TAG, "Not started: a visit is open, or the totals aren't back yet");
    return this->hold_answer_ = HoldAnswer::VISIT_OPEN;
  }
  if (this->open_) this->drop_event_();
  // Left by a cat that was in when the scale went silent.
  this->continues_ = false;
  this->early_.stop();
  this->taken_off_ = false;
  this->cancel_timeout("setup_over");
  this->hold_ = {true, false, millis(), get_box_monitor().lid_off()};
  ESP_LOGI(TAG, "Started: visits are held");
  return this->hold_answer_;
}

void Litterbox::setup_finish(bool sure) {
  this->hold_answer_ = HoldAnswer::OK;
  if (!this->hold_.on) return;
  this->hold_.touched_ms = millis();
  this->hold_sure_ = sure;
  this->hold_step_ = HoldStep::FINISH;
  this->hold_step_ms_ = millis();
}

void Litterbox::poll_setup_() {
  this->catch_taken_off_();
  if (!this->hold_.on) return;
  const uint32_t now = millis();
  Level level;
  switch (this->hold_step_) {
    case HoldStep::NONE:
      if (now - this->hold_.touched_ms < HOLD_MS) return;
      this->hold_step_ = HoldStep::END_LEFT;
      this->hold_step_ms_ = now;
      return;
    case HoldStep::FINISH:
      if (!this->judge_level_(level, FINISH_WAIT_MS)) return;
      this->setup_diff_g_ = level.delta_g;
      this->hold_answer_ = judge_finish(level, this->hold_.fresh, this->hold_sure_, this->setup_doubt_);
      this->hold_step_ = HoldStep::NONE;
      if (this->hold_answer_ != HoldAnswer::OK) {
        ESP_LOGW(TAG, "Not finished (%d): %+.0f g since the start", (int) this->hold_answer_, level.delta_g);
        return;
      }
      this->hold_step_ = HoldStep::END;
      this->hold_step_ms_ = now;
      return;
    case HoldStep::END:
    case HoldStep::END_LEFT: {
      if (!this->judge_level_(level, END_WAIT_MS)) return;
      const bool left = this->hold_step_ == HoldStep::END_LEFT;
      this->hold_step_ = HoldStep::NONE;
      if (left && now - this->hold_.touched_ms < HOLD_MS) return;  // touched while this waited
      this->setup_end_(level, left);
    }
  }
}

/** Where the box stands now against the last tare. False: not steady yet, and there is time left. */
bool Litterbox::judge_level_(Level &level, uint32_t wait_ms) const {
  const BoxMonitor &monitor = get_box_monitor();
  level.raw_kg = this->raw_kg_;
  level.steady = this->at_rest() && !std::isnan(this->raw_kg_);
  if (!level.steady && millis() - this->hold_step_ms_ < wait_ms) return false;
  // The last reading before a silence stays, and looks steady.
  if (this->watch_.silent()) level.steady = false;
  level.delta_g = (level.raw_kg - this->tare_.value - this->auto_tare_.value) * 1000.0f;
  level.what = judge_power_up(level.delta_g, monitor.absent(), -this->min_clean_event_weight_, monitor.config().lid_g,
                              this->lid_tolerance_, 2 * this->heavy_kg_() * 1000.0f);
  // Quiet for a while since the start: a lower reading may be the same loose wire.
  if (level.what == PowerUp::SCOOPED && this->watch_.was_silent()) level.what = PowerUp::HEAVIER;
  return true;
}

void Litterbox::setup_end_(const Level &level, bool timed_out) {
  BoxMonitor &monitor = get_box_monitor();
  const SetupHold hold = this->hold_;
  const HoldEnd end = !level.steady ? HoldEnd::DOUBT_KEEP_TARE
                                    : judge_hold_end(level.what, hold.fresh, timed_out, this->setup_doubt_);
  // Not timed out, any change was confirmed by the user, and that means a box with its lid on.
  const bool lid_on =
      level.steady && (level.what == PowerUp::UNCHANGED && !hold.fresh ? !hold.lid_off : !timed_out);
  const bool keep_tare = end == HoldEnd::UNKNOWN_KEEP_TARE || end == HoldEnd::DOUBT_KEEP_TARE;
  if (!timed_out) this->setup_doubt_ = false;
  if (end == HoldEnd::DOUBT || end == HoldEnd::DOUBT_KEEP_TARE) this->setup_doubt_ = true;
  this->hold_ = {};  // first: no event begins while it is on
  ESP_LOGI(TAG, "%s, %+.0f g: %s", timed_out ? "Timed out" : "Finished", level.delta_g,
           end == HoldEnd::SAME         ? "nothing changed"
           : end == HoldEnd::SCOOPED    ? "scooped"
           : end == HoldEnd::START_OVER ? "totals start over"
                                        : "totals unknown until the next clean");
  const bool new_tare = end != HoldEnd::SAME && !keep_tare;
  // Activity from before the end opens no event for a cat that gets in now. A
  // second later, because a reading has to be weighed with the new tare.
  this->set_timeout("setup_over", 1000, [this, new_tare]() {
    this->early_.start(millis());
    this->taken_off_ = new_tare;
  });
  if (end == HoldEnd::SAME) {
    if (lid_on) monitor.lid_is_on(level.raw_kg * 1000.0f);
    return;
  }
  // Both compare with a level from before.
  this->low_hold_.clear();
  this->refill_.clear();
  if (end == HoldEnd::SCOOPED || end == HoldEnd::START_OVER) {
    const float box_kg = this->empty_box_weight_->state / 1000.0f;
    this->set_waste_(0);
    this->set_visits_(0);
    this->set_litter_(end == HoldEnd::SCOOPED || box_kg > 0.0f ? level.raw_kg - box_kg : NAN);
  } else {
    this->forget_totals_();
  }
  if (new_tare) {
    this->tare_here_();
  } else if (hold.lid_off != monitor.lid_off()) {
    // The lid moved before the box left: without this it would be counted twice.
    const float lid_kg = monitor.config().lid_g / 1000.0f;
    this->tare_.value += monitor.lid_off() ? -lid_kg : lid_kg;
  }
  if (lid_on) monitor.lid_is_on((this->tare_.value + this->auto_tare_.value) * 1000.0f);
  this->publish_minutely_();
  this->write_();
  // Maybe a cat: ends when it has left, judged against the old tare.
  if (end == HoldEnd::DOUBT_KEEP_TARE && this->active_.on()) this->begin_partly_seen_();
}

/**
 * Nor does it open one for what comes off the new tare: a cat that was in, a
 * weight. Without one the tare stays too high for the next visit.
 */
void Litterbox::catch_taken_off_() {
  if (!this->taken_off_) return;
  const bool lighter = this->tared_kg_ < -0.3f;
  if (!this->open_ && this->active_.on() && !lighter) return;
  this->taken_off_ = false;
  if (!this->open_ && this->active_.on()) this->begin_partly_seen_();
}

bool Litterbox::set_calibration(float zero_counts, float counts_per_kg) {
  if (!good_calibration({zero_counts, counts_per_kg})) {
    ESP_LOGE(TAG, "Not a calibration (%.0f, %.0f): unchanged", zero_counts, counts_per_kg);
    return false;
  }
  this->apply_calibration_(zero_counts, counts_per_kg);
  this->write_();
  return true;
}

bool Litterbox::set_empty_box(float grams, bool measured) {
  const float was_g = this->empty_box_weight_->state;
  const bool can_measure = this->hold_.on && !std::isnan(this->raw_kg_) && !this->watch_.silent();
  if (!good_box_g(grams) || (measured && !can_measure)) {
    ESP_LOGW(TAG, "Empty Box Weight not set to %.0f g: %s", grams,
             good_box_g(grams) ? "no setup under way, or no reading" : "outside 500-5000 g");
    return false;
  }
  if (measured) {
    this->tare_here_();
    this->hold_.fresh = true;
    this->set_waste_(0);
    this->set_visits_(0);
    this->set_litter_(0);
  } else if (was_g > 0.0f && !std::isnan(this->litter_kg_)) {
    this->set_litter_(this->litter_kg_ + (was_g - grams) / 1000.0f);
  }
  this->empty_box_weight_->change(grams);
  this->publish_minutely_();
  this->write_();
  return true;
}

}  // namespace esphome::litterbox

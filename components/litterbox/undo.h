#pragma once
// What the box takes back once the weight shows it was wrong: a zero moved by a
// visit that ended too light, a refill that came off again, and an automatic raise
// of Full Litter Weight. No ESPHome here. `now` is millis(). Pure rules: the caller
// publishes and saves.

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace esphome::litterbox {

/** A moment that runs out. 0 = not running, so a real 0 is stored as 1. */
class Since {
 public:
  explicit Since(uint32_t lasts_ms) : lasts_ms_(lasts_ms) {}
  void start(uint32_t now) {
    at_ = now;
    on_ = true;
  }
  void stop() { on_ = false; }
  bool on() const { return on_; }
  /** Stops it when its time is over. */
  bool running(uint32_t now) {
    if (now - at_ >= lasts_ms_) on_ = false;
    return on_;
  }

 protected:
  uint32_t lasts_ms_, at_{0};
  bool on_{false};
};

/** After a visit that ended too light: the zero from before it, in case the weight
 *  comes back. */
class LowHold {
 public:
  bool held(uint32_t now) { return since_.running(now); }
  bool on() const { return since_.on(); }
  /** How far the zero has sunk since then. */
  float sunk_kg(float zero_kg) const { return since_.on() ? before_kg_ - zero_kg : 0.0f; }
  /** Keeps the zero from before the first low end; a second one only restarts the time. */
  void sink(float zero_kg, uint32_t now) {
    if (!held(now)) before_kg_ = zero_kg;
    since_.start(now);
  }
  void clear() { since_.stop(); }

 protected:
  Since since_{1800 * 1000UL};
  float before_kg_{0.0f};
};

/** A counted refill. If the same weight comes off again it was something set down. */
class RefillUndo {
 public:
  static constexpr float TOLERANCE_G = 50.0f;

  /** litter_before_kg is NAN when the box was scooped at the same time. */
  void refilled(float added_g, float litter_before_kg, float added_before_g, uint32_t now) {
    since_.start(now);
    added_g_ = added_g;
    litter_before_kg_ = litter_before_kg;
    added_before_g_ = added_before_g;
    full_before_kg_ = full_raised_kg_ = NAN;
  }
  /** The litter from before the refill no longer holds. */
  void cleaned() { litter_before_kg_ = NAN; }
  /** The refill also raised Full Litter Weight. */
  void raised(float from_kg, float to_kg) {
    full_before_kg_ = from_kg;
    full_raised_kg_ = to_kg;
  }
  bool active(uint32_t now) { return since_.running(now); }
  bool came_off(float taken_g) const { return since_.on() && taken_g > added_g_ - TOLERANCE_G; }
  /** Nothing else came off with it, so everything goes back to how it was. */
  bool only_that(float taken_g) const { return came_off(taken_g) && taken_g < added_g_ + TOLERANCE_G; }
  float added_g() const { return added_g_; }
  float litter_before_kg() const { return litter_before_kg_; }
  float added_before_g() const { return added_before_g_; }
  /** Full Litter Weight to go back to, or NAN if it wasn't raised or was changed since. */
  float full_before_kg(float full_now_kg) const {
    return std::fabs(full_now_kg - full_raised_kg_) < 0.01f ? full_before_kg_ : NAN;
  }
  void clear() { since_.stop(); }

 protected:
  Since since_{7200 * 1000UL};
  float added_g_{0.0f}, litter_before_kg_{NAN}, added_before_g_{NAN};
  float full_before_kg_{NAN}, full_raised_kg_{NAN};
};

/** An automatic raise of Full Litter Weight that RefillUndo doesn't cover: from a
 *  deep clean, an earlier refill, or one longer ago. */
class RaiseUndo {
 public:
  /** Raises in a row go back to the weight from before the first. */
  void raised(float from_kg, float to_kg, uint32_t now) {
    if (!since_.on()) before_kg_ = from_kg;
    raised_kg_ = to_kg;
    since_.start(now);
  }
  /** RefillUndo already took the last raise back to `kg`. */
  void full_is(float kg) { raised_kg_ = kg; }
  /** Forgets it after a deep clean, when its time is over, or when someone set the weight. */
  void check(float full_now_kg, bool deep_clean, uint32_t now) {
    if (since_.running(now) && (deep_clean || std::fabs(full_now_kg - raised_kg_) >= 0.01f)) since_.stop();
  }
  bool on() const { return since_.on(); }
  /** What Full Litter Weight goes back to once taken_g came off and left_kg is in, or
   *  NAN to leave it. A scoop takes less than min_g, or leaves more litter than before
   *  the raise. */
  float back_to(float taken_g, float left_kg, float min_g) const {
    if (!since_.on() || !(taken_g >= min_g) || !(left_kg <= before_kg_ + min_g / 1000.0f)) return NAN;
    return std::max(before_kg_, std::ceil(left_kg * 10.0f) / 10.0f);
  }
  void clear() { since_.stop(); }

 protected:
  Since since_{86400 * 1000UL};
  float before_kg_{NAN}, raised_kg_{NAN};
};

}  // namespace esphome::litterbox

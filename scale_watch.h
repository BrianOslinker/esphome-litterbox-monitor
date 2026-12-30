#pragma once
// Is the scale giving readings that mean anything, and what does the first
// steady one after a power-up say about what happened while it was off?
// Plain C++, so it runs in the host tests as well.
#include <cmath>
#include <cstdint>

/**
 * Notices an HX711 that has gone quiet. Fed the raw counts behind every reading
 * the weight filters accept, so no answer, readings out of range and one value
 * repeated exactly (a real cell's last bits never hold still) all count.
 */
class ScaleWatch {
 public:
  void set_limit(uint32_t ms) { limit_ms_ = ms; }
  void reading(float counts, uint32_t now_ms) {
    if (counts == last_counts_) return;
    last_counts_ = counts;
    last_ms_ = now_ms;
    started_ = true;
    silent_ = false;
  }
  /** Call often: the time counts from the first call until a reading arrives. */
  bool check(uint32_t now_ms) {
    if (!started_) {
      started_ = true;
      last_ms_ = now_ms;
    } else if (now_ms - checked_ms_ > STALL_MS) {
      // Nobody could look: a blocked main loop (a slow name lookup) is not a
      // silent scale. Give the readings the time back, but no more than has
      // passed: the overdue one may have come in just before this call.
      const uint32_t blocked = now_ms - checked_ms_;
      last_ms_ = now_ms - last_ms_ > blocked ? last_ms_ + blocked : now_ms;
    }
    checked_ms_ = now_ms;
    // Latched, so the 49-day wrap of millis() can't end a long silence.
    if (now_ms - last_ms_ >= limit_ms_) silent_ = was_silent_ = true;
    return silent_;
  }
  /** As of the last check(). */
  bool silent() const { return silent_; }
  /** It has gone silent at some point since the start. */
  bool was_silent() const { return was_silent_; }

 private:
  static const uint32_t STALL_MS = 2000;
  uint32_t limit_ms_ = 10000;
  uint32_t checked_ms_ = 0;
  uint32_t last_ms_ = 0;
  float last_counts_ = NAN;
  bool started_ = false;
  bool silent_ = false;
  bool was_silent_ = false;
};

inline ScaleWatch &get_scale_watch() {
  static ScaleWatch instance;
  return instance;
}

enum class PowerUp : uint8_t {
  UNCHANGED,  // nothing happened: totals come back
  SCOOPED,    // lighter: totals start over
  HEAVIER,    // a visit or a top-up nobody saw: totals unknown
  OCCUPIED,   // heavy enough to be a cat still in the box: unknown, and don't tare on it
  LID_OFF,    // lighter by just the lid: unknown
  BOX_AWAY,   // nothing to judge until it is back
};

/** `delta_g`: the steady reading against the last tare. `min_cat_g`: the lightest known cat, 0 if none. */
inline PowerUp judge_power_up(float delta_g, bool box_away, float noise_g, float lid_g, float lid_tol_g,
                              float min_cat_g) {
  if (box_away) return PowerUp::BOX_AWAY;
  if (std::fabs(delta_g) <= noise_g) return PowerUp::UNCHANGED;
  if (delta_g > 0.0f) return min_cat_g > 0.0f && delta_g > 0.5f * min_cat_g ? PowerUp::OCCUPIED : PowerUp::HEAVIER;
  if (lid_g > 0.0f && std::fabs(-delta_g - lid_g) <= lid_tol_g) return PowerUp::LID_OFF;
  return PowerUp::SCOOPED;
}

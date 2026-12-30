#pragma once
// What setting up the box changes. The decisions, free of ESPHome so they run
// on the Mac (tools/mains/host_test).

#include <cmath>
#include <cstdint>

#include "scale_watch.h"

namespace box {

static const int CATS = 5;

/** kg; 0 clears. Negative would make every reading match the cat, grams none, and a tiny one the waste. */
inline bool good_cat_kg(float kg) { return kg == 0.0f || (kg >= 1.0f && kg <= 20.0f); }

/** The empty box with its lid, and the lid alone (0: no lid), in grams. */
inline bool good_box_g(float g) { return g >= 500.0f && g <= 5000.0f; }
inline bool good_lid_g(float g) { return g >= 0.0f && g <= 2000.0f; }
/** The setup page's lid, which it weighs: under 20 g none came off. The app's orders keep good_lid_g. */
inline bool good_page_lid_g(float g) { return g == 0.0f || (g >= 20.0f && g <= 2000.0f); }

/** How raw counts become kilograms. Negative counts per kg: a cell wired the other way round. */
struct ScaleCal { float zero_counts, counts_per_kg; };

/** 1 count per kg is what a new box starts with. */
inline bool calibrated(const ScaleCal &c) { return c.counts_per_kg != 1.0f; }

/** A real cell gives tens of thousands of counts per kg; without a weight on it there is only noise. */
inline bool good_calibration(const ScaleCal &c) {
  return std::isfinite(c.zero_counts) && std::isfinite(c.counts_per_kg) && fabsf(c.counts_per_kg) >= 1000.0f;
}

/** The box's own tare (kg) under the new calibration: the same counts, or 0 the first time. */
inline float carried_tare_kg(const ScaleCal &was, const ScaleCal &now, float tare_kg) {
  if (!calibrated(was)) return 0.0f;
  return (tare_kg * was.counts_per_kg + was.zero_counts - now.zero_counts) / now.counts_per_kg;
}

/** Calibrations saved since the start, by any route. */
inline uint32_t &calibration_count() {
  static uint32_t n = 0;
  return n;
}

/** The level the box stands at, against the last tare. Not `steady`: the rest means nothing. */
struct Level {
  bool steady = false;
  PowerUp what = PowerUp::UNCHANGED;
  float raw_kg = NAN, delta_g = NAN;
};

/** What judge_level (litterbox-monitor.yaml) last found. */
inline Level &judged_level() {
  static Level level;
  return level;
}

/**
 * While the box is being set up nothing on the scale is a visit or a clean. In RAM only: a
 * restart ends it. `fresh`: first calibration, or the empty box was weighed, during this
 * hold, so the old tare and totals say nothing about the box. `lid_off`: it was at the start.
 */
struct SetupHold { bool on, fresh; uint32_t touched_ms; bool lid_off; };

inline SetupHold &setup_hold() {
  static SetupHold hold{};
  return hold;
}

/**
 * This long after the last touch, the user has walked away. The wait for a steady reading
 * comes on top: together no more than 15 min.
 */
static const uint32_t HOLD_MS = 14 * 60 * 1000;

enum class HoldAnswer : uint8_t { OK, VISIT_OPEN, BOX_AWAY, LID_OFF, MOVING, CHANGED };

/**
 * May the hold end here? By weight alone the known weight, or a cat, can pass for a scooped or
 * refilled box, and in doubt even an unchanged one. `sure`: the user says that it is the box.
 */
inline HoldAnswer judge_finish(const Level &level, bool fresh, bool sure, bool doubt = false) {
  if (level.what == PowerUp::BOX_AWAY) return HoldAnswer::BOX_AWAY;
  if (!level.steady) return HoldAnswer::MOVING;
  // Fresh, or the old tare maybe a weight's: that it is lighter by just the lid is chance.
  if (level.what == PowerUp::LID_OFF && !fresh && !doubt) return HoldAnswer::LID_OFF;
  if ((level.what != PowerUp::UNCHANGED || doubt) && !fresh && !sure) return HoldAnswer::CHANGED;
  return HoldAnswer::OK;
}

/**
 * What becomes of the totals and the tare. All but the first three forget the totals. DOUBT: nobody
 * knows if it is the box alone (a known weight, a cat), so no clean counts until that is settled (in_doubt).
 */
enum class HoldEnd : uint8_t { SAME, SCOOPED, START_OVER, UNKNOWN, UNKNOWN_KEEP_TARE, DOUBT, DOUBT_KEEP_TARE };

/** `doubt`: it was there already when the hold began, so the tare may be the known weight's. */
inline HoldEnd judge_hold_end(PowerUp level, bool fresh, bool timed_out, bool doubt = false) {
  if (!timed_out && fresh) return HoldEnd::START_OVER;
  switch (level) {
    case PowerUp::UNCHANGED: return fresh ? HoldEnd::DOUBT : HoldEnd::SAME;
    case PowerUp::SCOOPED: return timed_out ? HoldEnd::DOUBT : doubt ? HoldEnd::UNKNOWN : HoldEnd::SCOOPED;
    case PowerUp::HEAVIER: return timed_out ? HoldEnd::DOUBT : HoldEnd::UNKNOWN;
    case PowerUp::OCCUPIED:
      // Timed out, maybe a cat. Confirmed, it is the box: with the old tare its litter would pass
      // for a cat. In doubt all the same, because a cat may be in it.
      return timed_out ? HoldEnd::DOUBT_KEEP_TARE : HoldEnd::DOUBT;
    case PowerUp::LID_OFF: return timed_out ? HoldEnd::DOUBT : doubt ? HoldEnd::UNKNOWN : HoldEnd::UNKNOWN_KEEP_TARE;
    case PowerUp::BOX_AWAY: break;
  }
  return HoldEnd::UNKNOWN_KEEP_TARE;
}

}  // namespace box

#pragma once
// Battery box: what Pet Assistant asks of the box while it sleeps. The decisions,
// free of ESPHome so they run on the Mac (tools/battery/host_test).
//
// The app leaves an order on the broker, retained, and the box finds it at its
// next check-in. Each order has an id. The box names the last one it dealt with,
// and what came of it, in every check-in: that, and not a value that happens to
// match, tells the app it is done. An order it has dealt with is never carried
// out twice, however often the broker sends it.
//
//   cmd/settings  {"id":"1f2e3d4c","litter_full_kg":4.6,"deep_clean_days":21,
//                  "cat1_kg":5.4,"cat2_kg":7.1,
//                  "box_g":1690,"lid_g":491,
//                  "auto_box_weight":true,"auto_full_litter":false}   any of the values
//   cmd/clean     {"id":"1f2e3d4c","do":"scoop","visits":3,"waste_g":146}
//                 {"id":"1f2e3d4c","do":"deep_clean","at":1798000000}

#include <cmath>
#include <cstdint>
#include <cstring>

namespace battery {

/** What came of an order. Kept in flash: the numbers never change. */
enum class OrderResult : uint8_t { NONE = 0, APPLIED = 1, REFUSED = 2, CHANGED = 3 };

/** As the check-in says it; null = no order yet. */
inline const char *order_result_str(uint8_t r) {
  switch (static_cast<OrderResult>(r)) {
    case OrderResult::APPLIED: return "applied";
    case OrderResult::REFUSED: return "refused";
    case OrderResult::CHANGED: return "changed";
    default: return nullptr;
  }
}

/** An order's id from its 8 lowercase hex characters; 0 = not one. */
inline uint32_t order_id(const char *s) {
  if (s == nullptr || strlen(s) != 8) return 0;
  uint32_t id = 0;
  for (; *s; s++) {
    if (*s >= '0' && *s <= '9') id = id << 4 | static_cast<uint32_t>(*s - '0');
    else if (*s >= 'a' && *s <= 'f') id = id << 4 | static_cast<uint32_t>(*s - 'a' + 10);
    else return 0;
  }
  return id;
}

/** The id as the check-in says it; null = no order yet. `buf` holds 9. */
inline const char *order_id_str(uint32_t id, char *buf) {
  if (id == 0) return nullptr;
  for (int i = 0; i < 8; i++) buf[i] = "0123456789abcdef"[id >> (28 - 4 * i) & 15];
  buf[8] = '\0';
  return buf;
}

static const int ORDER_CATS = 2;

/** New values for the box's settings; NAN = not in the order. */
struct SettingsOrder {
  uint32_t id = 0;
  float litter_full_kg = NAN;
  float deep_clean_days = NAN;
  float cat_kg[ORDER_CATS] = {NAN, NAN};
  float box_g = NAN, lid_g = NAN;  // the empty box with its lid; the lid
  int8_t auto_box_weight = -1;     // -1 = not in the order, 0 = off, 1 = on
  int8_t auto_full_litter = -1;    // -1 = not in the order, 0 = off, 1 = on
  /** Everything in it was a value this firmware knows, within its limits. */
  bool good = true;

  /** Takes one of its values; NAN for one that is no number. */
  void take(const char *key, float v) {
    if (strcmp(key, "litter_full_kg") == 0) set_(litter_full_kg, v, 0.1f, 20.0f);
    else if (strcmp(key, "deep_clean_days") == 0) set_(deep_clean_days, roundf(v) == v ? v : NAN, 7.0f, 30.0f);
    else if (strcmp(key, "cat1_kg") == 0) set_(cat_kg[0], v, 1.0f, 20.0f);
    else if (strcmp(key, "cat2_kg") == 0) set_(cat_kg[1], v, 1.0f, 20.0f);
    else if (strcmp(key, "box_g") == 0) set_(box_g, v, 500.0f, 5000.0f);
    else if (strcmp(key, "lid_g") == 0) set_(lid_g, v, 0.0f, 2000.0f);
    else good = false;
  }

  /** Takes one of its boolean switches. */
  void take_bool(const char *key, bool v) {
    if (strcmp(key, "auto_box_weight") == 0) auto_box_weight = v ? 1 : 0;
    else if (strcmp(key, "auto_full_litter") == 0) auto_full_litter = v ? 1 : 0;
    else good = false;
  }

  bool empty() const {
    return std::isnan(litter_full_kg) && std::isnan(deep_clean_days) && std::isnan(cat_kg[0]) && std::isnan(cat_kg[1]) &&
           std::isnan(box_g) && std::isnan(lid_g) && auto_box_weight < 0 && auto_full_litter < 0;
  }

 private:
  void set_(float &to, float v, float min, float max) {
    if (v >= min && v <= max) to = v;
    else good = false;
  }
};

/** All of an order or none: half of one would be confirmed as the whole. */
inline OrderResult judge(const SettingsOrder &o) {
  return o.good && !o.empty() ? OrderResult::APPLIED : OrderResult::REFUSED;
}

/** Is this an order the box has yet to deal with? */
inline bool is_new_order(uint32_t id, uint32_t last) { return id != 0 && id != last; }

enum class Clean : uint8_t { NONE, SCOOP, DEEP_CLEAN };

/** A clean the box did not notice, as the app was told of it. */
struct CleanOrder {
  uint32_t id = 0;
  Clean what = Clean::NONE;
  // Scoop: what the app showed when it was pressed.
  float visits = NAN, waste_g = NAN;
  // Deep clean: when it was pressed, Unix seconds.
  uint32_t at = 0;
};

inline Clean clean_of(const char *what) {
  if (what == nullptr) return Clean::NONE;
  if (strcmp(what, "scoop") == 0) return Clean::SCOOP;
  return strcmp(what, "deep_clean") == 0 ? Clean::DEEP_CLEAN : Clean::NONE;
}

/**
 * A scoop makes what the scale reads the new zero, up to an hour after it was
 * pressed. A visit or a scoop since then would be wiped out with it, and either
 * moves the totals, so they have to be the ones the app showed.
 */
inline OrderResult judge_scoop(const CleanOrder &o, float visits, float waste_g) {
  if (!std::isfinite(o.visits) || !std::isfinite(o.waste_g)) return OrderResult::REFUSED;
  // The check-in rounds the waste to a gram; false for totals not known.
  return visits == o.visits && fabsf(waste_g - o.waste_g) <= 1.0f ? OrderResult::APPLIED : OrderResult::CHANGED;
}

/** The scoop still to be taken over, once the scale stands still. */
inline CleanOrder &waiting_scoop() {
  static CleanOrder order;
  return order;
}

/** `now` and `last` in Unix seconds; 0 = clock not set, no deep clean seen yet. */
inline OrderResult judge_deep_clean(const CleanOrder &o, uint32_t now, uint32_t last) {
  static const uint32_t SANE = 1700000000, AHEAD_S = 300;
  if (o.at < SANE || (now >= SANE && o.at > now + AHEAD_S)) return OrderResult::REFUSED;
  return last > o.at ? OrderResult::CHANGED : OrderResult::APPLIED;
}

/**
 * Has "stay awake" lasted long enough? The app ends it well before this. If the
 * app is down, or someone left the topic on "on", it would empty the battery.
 */
inline bool hold_over(bool held, uint32_t now_ms, uint32_t since_ms, uint32_t limit_ms) {
  return held && now_ms - since_ms >= limit_ms;
}

}  // namespace battery

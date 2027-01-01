#pragma once
// What the mains box tells Pet Assistant over MQTT: `stats`, its check-in, and
// `live`, the scale now. The battery box's formats, less what only a box that
// sleeps can say. Free of ESPHome, so it runs on the Mac (tools/mains/host_test).
// The app's side: BoxCheckInSchema and BoxLiveReadingSchema.
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace box {

// Appends to a JSON buffer; `p` stops at `end` once it is full.
__attribute__((format(printf, 3, 4))) inline void jput(char *&p, char *end, const char *fmt, ...) {
  if (p >= end) return;
  va_list args;
  va_start(args, fmt);
  int n = vsnprintf(p, end - p, fmt, args);
  va_end(args);
  if (n > 0) p += n < end - p ? n : end - p - 1;
}

inline void jnum(char *&p, char *end, const char *key, double v, int dec) {
  if (std::isfinite(v))
    jput(p, end, "\"%s\":%.*f,", key, dec, v);
  else
    jput(p, end, "\"%s\":null,", key);
}

inline void jbool(char *&p, char *end, const char *key, bool v) { jput(p, end, "\"%s\":%s,", key, v ? "true" : "false"); }

inline void jstr(char *&p, char *end, const char *key, const char *v) {
  if (v == nullptr) return jput(p, end, "\"%s\":null,", key);
  jput(p, end, "\"%s\":\"", key);
  for (; *v; v++) {
    if (*v == '"' || *v == '\\') jput(p, end, "\\");
    jput(p, end, "%c", static_cast<unsigned char>(*v) < 0x20 ? ' ' : *v);
  }
  jput(p, end, "\",");
}

/** Puts the closing brace where the last comma is. The buffer keeps a byte spare for it. */
inline void jclose(char *&p, char *buf) {
  if (p > buf && p[-1] == ',') p--;
  *p++ = '}';
  *p = '\0';
}

/** What every litter box says of itself, mains or battery. */
struct CheckIn {
  uint32_t at = 0;           // Unix seconds; 0 = clock not set
  uint32_t heartbeat_s = 0;  // check-in interval
  int pending = 0;           // visits the broker hasn't confirmed
  // The running build (box_build.h).
  const char *project = nullptr;
  uint32_t chip = 0;
  uint32_t slot = 0;  // app slot size, bytes
  const char *fw = nullptr;
  // Firmware updates from the app: a box that takes none leaves them null.
  const char *ota_send = nullptr;
  const char *ota_result = nullptr;
  const char *ota_reason = nullptr;
  // The running totals: NAN = unknown.
  float waste_g = NAN;
  float litter_kg = NAN;
  float litter_full_kg = NAN;   // Full Litter Weight; 0 = not set
  float visits = NAN;           // since the last clean
  uint32_t deep_clean_due = 0;  // Unix seconds; 0 = no deep clean seen yet
  float deep_clean_days = NAN;  // Litter Change Interval
  // The cats by name, and what the box takes them to weigh; 0 = not set.
  const char *cat_name[2] = {nullptr, nullptr};
  float cat_kg[2] = {NAN, NAN};
  float scale_kg = NAN;            // all that stands on the scale
  float box_g = NAN, lid_g = NAN;  // Empty Box Weight, 0 = not set; Lid Weight, 0 = no lid
  // The last orders from the app and what came of them (box_orders.h).
  const char *set_id = nullptr;
  const char *set_result = nullptr;
  const char *clean_id = nullptr;
  const char *clean_result = nullptr;
  // Scale health, box tracking and device diagnostics shared by both boxes.
  bool scale_problem = false;
  const char *box_state = nullptr;
  float zero_drift_g = NAN;
  uint32_t calibrated_at = 0;  // Unix seconds; 0 = never
  uint32_t uptime_s = 0;       // seconds since boot; on a sleeping box, since wake
  const char *reset_reason = nullptr;
  float rssi = NAN;
  bool cal_page = false;      // it serves /calibrate or /setup
  int missing_mask = 0;       // cells that don't answer, a bit each (1-chip: 0 or 1)
  bool base_unstable = false;
  float wobble_g = NAN;         // of the last visit long enough to say
  float measured_box_g = NAN;   // empty box weighed at the last deep clean; NAN = none yet
  float chip_temp_c = NAN;      // ESP32 internal temperature sensor; NAN = unknown
  float litter_added_g = NAN;   // litter poured in the last top-up or deep clean; NAN = unknown
  bool auto_box_weight = false;   // deep cleans update Empty Box Weight automatically
  bool auto_full_litter = false;  // refills past full raise Full Litter Weight automatically
};

inline void check_in_head(char *&p, char *end, const CheckIn &c) {
  jstr(p, end, "kind", "litterbox");
  jnum(p, end, "at", c.at ? static_cast<double>(c.at) : NAN, 0);
  jnum(p, end, "heartbeat_s", c.heartbeat_s, 0);
  jnum(p, end, "pending", c.pending, 0);
  jstr(p, end, "project", c.project);
  jnum(p, end, "chip", c.chip, 0);
  jnum(p, end, "slot", c.slot, 0);
  jstr(p, end, "fw", c.fw);
  jstr(p, end, "ota_send", c.ota_send);
  jstr(p, end, "ota_result", c.ota_result);
  jstr(p, end, "ota_reason", c.ota_reason);
}

inline void check_in_contents(char *&p, char *end, const CheckIn &c) {
  jnum(p, end, "waste_g", c.waste_g, 0);
  jnum(p, end, "litter_kg", c.litter_kg, 3);
  jnum(p, end, "litter_full_kg", c.litter_full_kg > 0 ? c.litter_full_kg : NAN, 3);
  jnum(p, end, "visits_since_clean", c.visits, 0);
  jnum(p, end, "deep_clean_due", c.deep_clean_due ? static_cast<double>(c.deep_clean_due) : NAN, 0);
  jnum(p, end, "deep_clean_days", c.deep_clean_days, 0);
  jstr(p, end, "cat1", c.cat_name[0]);
  jnum(p, end, "cat1_kg", c.cat_kg[0] > 0 ? c.cat_kg[0] : NAN, 2);
  jstr(p, end, "cat2", c.cat_name[1]);
  jnum(p, end, "cat2_kg", c.cat_kg[1] > 0 ? c.cat_kg[1] : NAN, 2);
  jnum(p, end, "box_g", c.box_g > 0 ? c.box_g : NAN, 0);
  jnum(p, end, "lid_g", c.lid_g, 0);
  jnum(p, end, "scale_kg", c.scale_kg, 3);
  jstr(p, end, "set_id", c.set_id);
  jstr(p, end, "set_result", c.set_result);
  jstr(p, end, "clean_id", c.clean_id);
  jstr(p, end, "clean_result", c.clean_result);
}

inline void check_in_diagnostics(char *&p, char *end, const CheckIn &c) {
  jbool(p, end, "scale_problem", c.scale_problem);
  jstr(p, end, "box_state", c.box_state);
  jnum(p, end, "zero_drift_g", c.zero_drift_g, 0);
  jnum(p, end, "calibrated_at", c.calibrated_at ? static_cast<double>(c.calibrated_at) : NAN, 0);
  jnum(p, end, "uptime_s", c.uptime_s, 0);
  jstr(p, end, "reset_reason", c.reset_reason);
  jnum(p, end, "rssi", c.rssi, 0);
  jbool(p, end, "cal_page", c.cal_page);
  jnum(p, end, "missing_cells_mask", c.missing_mask, 0);
  jbool(p, end, "base_unstable", c.base_unstable);
  jnum(p, end, "wobble_g", c.wobble_g, 0);
  jnum(p, end, "measured_box_g", c.measured_box_g, 0);
  jnum(p, end, "chip_temp_c", c.chip_temp_c, 1);
  jnum(p, end, "litter_added_g", c.litter_added_g, 0);
  jbool(p, end, "auto_box_weight", c.auto_box_weight);
  jbool(p, end, "auto_full_litter", c.auto_full_litter);
}

/** Holds mains_stats_json() with every field at its longest (host test). */
static const size_t MAINS_STATS_LEN = 1536, MAINS_LIVE_LEN = 160;

/** For ${mqtt_topic}/stats, kept by the broker. */
inline void mains_stats_json(char *buf, size_t len, const CheckIn &c) {
  char *p = buf, *end = buf + len - 1;
  jput(p, end, "{");
  check_in_head(p, end, c);
  jstr(p, end, "power", "mains");  // without it the app takes the box for one that sleeps
  check_in_contents(p, end, c);
  check_in_diagnostics(p, end, c);
  jclose(p, buf);
}

/** What only the box's own page says (components/box_page/status.html). */
struct PageFacts {
  const char *name;
  bool calibrated;
  bool cat;
  bool lid_off;
  bool visit;  // a visit or cleaning is going on
  int held;    // visits whose time a restart would lose
  bool wifi;
  bool broker;
  float wobble_max_g;
};

/** Holds mains_page_json() with every field at its longest (host test). */
static const size_t MAINS_PAGE_LEN = 640;

inline void mains_page_json(char *buf, size_t len, const CheckIn &c, const PageFacts &g) {
  char *p = buf, *end = buf + len - 1;
  jput(p, end, "{");
  jstr(p, end, "name", g.name);
  jnum(p, end, "kg", c.scale_kg, 3);
  jbool(p, end, "calibrated", g.calibrated);
  jbool(p, end, "cat", g.cat);
  jstr(p, end, "box_state", c.box_state);
  jbool(p, end, "lid_off", g.lid_off);
  jbool(p, end, "visit", g.visit);
  jnum(p, end, "held", g.held, 0);
  jbool(p, end, "problem", c.scale_problem);
  jbool(p, end, "unstable", c.base_unstable);
  jnum(p, end, "cal_at", c.calibrated_at ? static_cast<double>(c.calibrated_at) : NAN, 0);
  jnum(p, end, "drift", c.zero_drift_g, 0);
  jnum(p, end, "wobble", c.wobble_g, 0);
  jnum(p, end, "wobble_max", g.wobble_max_g, 0);
  jnum(p, end, "rssi", g.wifi ? c.rssi : NAN, 0);  // the sensor keeps its last reading
  jbool(p, end, "broker", g.broker);
  jnum(p, end, "pending", c.pending, 0);
  jbool(p, end, "clock", c.at != 0);
  jstr(p, end, "fw", c.fw);
  jnum(p, end, "uptime", c.uptime_s, 0);
  jstr(p, end, "reset", c.reset_reason);
  jstr(p, end, "cal", "/setup");  // components/setup_page
  jclose(p, buf);
}

/** For ${mqtt_topic}/live, not kept. `litter_kg`: NAN unless the box is at rest with its lid on. */
inline void mains_live_json(char *buf, size_t len, float kg, float litter_kg, bool cat_inside, const char *box_state,
                            float tared_g = NAN) {
  char *p = buf, *end = buf + len - 1;
  jput(p, end, "{");
  jnum(p, end, "kg", kg, 3);
  jnum(p, end, "litter_kg", cat_inside ? NAN : litter_kg, 3);
  jbool(p, end, "cat_inside", cat_inside);
  jnum(p, end, "tared_g", tared_g, 0);
  // The app refuses the whole message if this is null.
  if (box_state) jstr(p, end, "box_state", box_state);
  jclose(p, buf);
}

/**
 * Litter in the box by its weight, in kg: what stands there less the empty box
 * and the waste in it. NAN if any of them is unknown, or for less than nothing.
 */
inline float litter_by_weight(float level_kg, float box_g, float waste_g) {
  if (!(box_g > 0.0f)) return NAN;
  const float kg = level_kg - box_g / 1000.0f - waste_g / 1000.0f;
  return kg > -0.1f ? fmaxf(kg, 0.0f) : NAN;
}

/** Changes when the app should hear of it now. Leaves out what always moves: times, signal, the scale itself. */
inline uint32_t fingerprint(const CheckIn &c) {
  char text[400];
  char *p = text, *end = text + sizeof(text);
  jput(p, end, "%d,%.0f,%.2f,%.3f,%.0f,%u,%.0f,%.2f,%.2f,%.0f,%.0f,", c.pending, c.waste_g, c.litter_kg, c.litter_full_kg, c.visits,
       static_cast<unsigned>(c.deep_clean_due), c.deep_clean_days, c.cat_kg[0], c.cat_kg[1], c.box_g, c.lid_g);
  for (const char *s : {c.set_id, c.set_result, c.clean_id, c.clean_result, c.box_state}) jput(p, end, "%s,", s ? s : "");
  jput(p, end, "%d,%d,%d,%.0f,%.0f,%d,%d", c.scale_problem, c.base_unstable, c.missing_mask, c.measured_box_g,
       c.litter_added_g, c.auto_box_weight, c.auto_full_litter);
  uint32_t h = 2166136261u;
  for (const char *q = text; q < p; q++) h = (h ^ static_cast<uint8_t>(*q)) * 16777619u;
  return h;
}

/** When `stats` is due. In milliseconds of running time, which may wrap. */
class CheckInTimer {
 public:
  void connected(uint32_t now_ms) {
    connected_ms_ = now_ms;
    first_ = again_ = true;
  }
  bool due(uint32_t now_ms, uint32_t fingerprint) const {
    if (first_) return true;
    if (!ever_ || now_ms - sent_ms_ < GAP_MS) return false;
    return fingerprint != said_ || (again_ && now_ms - connected_ms_ >= AGAIN_MS) || now_ms - sent_ms_ >= EVERY_MS;
  }
  /** Only once it went out. */
  void sent(uint32_t now_ms, uint32_t fingerprint) {
    if (now_ms - connected_ms_ >= AGAIN_MS) again_ = false;
    first_ = false;
    ever_ = true;
    sent_ms_ = now_ms;
    said_ = fingerprint;
  }

  static const uint32_t EVERY_MS = 300000;

 private:
  // The app takes the first after a connection as sent before the box had read its orders.
  static const uint32_t GAP_MS = 2000, AGAIN_MS = 10000;
  uint32_t connected_ms_ = 0, sent_ms_ = 0, said_ = 0;
  bool first_ = false, again_ = false, ever_ = false;
};

inline CheckInTimer &check_in_timer() {
  static CheckInTimer timer;
  return timer;
}

}  // namespace box

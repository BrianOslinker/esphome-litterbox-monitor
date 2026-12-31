#pragma once
// Visit blob: what the device publishes so a visit can be replayed
// off-device exactly as the state machine saw it.
//
// One message per visit on visit/last (QoS 1, retained), binary:
//
//   "LBV1"  u32 n  int16 x n (little-endian)  JSON trailer
//
// The samples are the WeightBuffer's codes verbatim. On the device they go
// to the journal as the visit runs and the trailer is streamed in after
// them at the end, so the frame only ever exists whole on flash. The
// trailer follows the last sample: identity, timing, the zone table that
// decodes the codes, the device verdict and the configuration it ran
// under. Published for short events too (visit null), so the hub sees what
// the device skipped.
//
// Replay: rebuild the buffer from the raw codes and zones, then feed
// sample_to_grams(i) to process_sample(i) in order. The zone for sample i
// is opened by process_sample(i-1), same on device and replay. Drops list
// (index, gap_ms) for every accepted sample that arrived more than
// DROP_GAP_MS after the previous one; the analyzer is index-based, so that
// is all replay needs to know about time.
//
// Hub side: n = readUInt32LE(4); samples = Int16Array at byte 8;
// meta = JSON.parse(bytes from 8 + 2n).
//
// Pure string building: no ESPHome or MQTT symbols, so the replay harness
// can share the format.
#include "state_analyzer.h"
#include "visit_time.h"

#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <functional>

struct SampleDrop {
  int index;        // the sample that arrived late
  uint16_t gap_ms;  // since the previous accepted sample
};

/** How counts became weight: for telling a change in a cat from one in the scale. */
struct BlobCalibration {
  float coefficient;       // counts/kg, 1 = never calibrated
  float tare;              // counts with nothing on the scale
  time_t at;               // 0 = unknown
  float zero_drift_g;      // at the last check of the empty scale, NAN = never checked
  const float *trims = nullptr;  // one per cell, only where each cell has its own chip
  int trim_count = 0;
};

/** Everything finalize() ran under that is not in StateResult or BoxEvent. */
struct BlobConfig {
  float cat_weights_kg[SA_MAX_CATS];
  // Whose they are: a place can pass to another cat before the record is read.
  const char *cat_names[SA_MAX_CATS];  // no quotes or backslashes; empty or null = no cat
  float sd_threshold_g;
  float tare_kg;
  float auto_tare_kg;
  float spike_threshold_kg;
  float vibration_threshold_kg;
  int activity_off_s;
  int event_timeout_s;
  BoxConfig box;
  BlobCalibration calibration;
};

struct BlobEnd {
  time_t id;      // event_start epoch — the correlation key
  time_t ended;
  bool clock_valid;
  bool hold = false;  // leave the three above unwritten, for VisitStore to fill in (visit_time.h)
  int duration_s;
  int samples;    // accepted samples (sample index at the end)
  bool long_enough;
  bool continued;
  bool low_end = false;    // ended well below its start with nothing to explain it: not counted
  float recovered_g = 0.0f;  // came back up this much to where it stood before a low end: not waste
  bool silent = false;     // the scale stopped answering during it: how it ended wasn't seen
  const StateResult *visit;  // null when not long enough
  const BoxEvent *box;
  const char *project;
  const char *version;
  const char *build = "";  // which firmware exactly: `version` is the same for all of them
};

/** Takes the next `n` bytes of the frame; false stops the writer. */
using BlobSink = std::function<bool(const char *data, size_t n)>;

class VisitRecorder {
 public:
  static const int MAX_DROPS = 256;
  static const uint32_t DROP_GAP_MS = 150;

  void begin(time_t id) {
    id_ = id;
    drop_count_ = 0;
    drops_overflow_ = false;
    last_ms_ = 0;
  }

  /** Call once per accepted sample, before the buffer push. */
  void sample(int index, uint32_t now_ms) {
    if (last_ms_ != 0) {
      uint32_t gap = now_ms - last_ms_;
      if (gap > DROP_GAP_MS) {
        if (drop_count_ < MAX_DROPS) {
          drops_[drop_count_++] = {index, static_cast<uint16_t>(gap > 65535 ? 65535 : gap)};
        } else {
          drops_overflow_ = true;
        }
      }
    }
    last_ms_ = now_ms;
  }

  /** The frame's first 8 bytes: "LBV1" and the sample count, little-endian. */
  static void header(uint8_t out[8], int count) {
    memcpy(out, "LBV1", 4);
    uint32_t n = static_cast<uint32_t>(count);
    for (int i = 0; i < 4; i++) out[4 + i] = static_cast<uint8_t>(n >> (8 * i));
  }

  /** Where a held visit's unwritten times start in the frame. */
  static uint32_t time_gap(int count) { return 8 + 2 * static_cast<uint32_t>(count) + strlen(HELD_HEAD); }

  /**
   * The trailer, streamed to `out` in pieces. On the device the header and
   * samples are already in the journal and this is all that is left.
   * Returns the trailer length, or 0 if `out` refused a piece.
   */
  size_t write_trailer(const WeightBuffer &buf, const BlobEnd &e, const BlobConfig &c, const BlobSink &out) {
    Cursor w{this, &out};
    trailer_(w, buf, e, c);
    w.flush();
    return w.failed ? 0 : w.total;
  }

  /** The whole frame, header to trailer, for tools that hold it in memory. */
  size_t write_frame(const WeightBuffer &buf, const BlobEnd &e, const BlobConfig &c, const BlobSink &out) {
    uint8_t h[8];
    header(h, buf.count());
    if (!out(reinterpret_cast<const char *>(h), 8)) return 0;
    for (int i = 0; i < buf.count(); i++) {
      int16_t v = buf.raw_sample(i);
      uint8_t le[2] = {static_cast<uint8_t>(v & 0xFF), static_cast<uint8_t>((v >> 8) & 0xFF)};
      if (!out(reinterpret_cast<const char *>(le), 2)) return 0;
    }
    size_t t = write_trailer(buf, e, c, out);
    return t ? 8 + 2 * static_cast<size_t>(buf.count()) + t : 0;
  }

 private:
  static const size_t STAGE = 1024;
  static constexpr const char *HELD_HEAD = "{\"clock_valid\":";

  /**
   * Formats into the staging buffer and hands it to the sink whenever the
   * next piece would not fit. Every printf below is well under STAGE, so a
   * piece that does not fit an empty buffer is a bug, reported as failure.
   */
  struct Cursor {
    VisitRecorder *r;
    const BlobSink *out;
    size_t used = 0;
    size_t total = 0;
    bool failed = false;
    void flush() {
      if (failed || used == 0) return;
      if (!(*out)(r->stage_, used)) failed = true;
      total += used;
      used = 0;
    }
    /** All ones: flash stays as erased there, to be programmed later. */
    void unwritten(size_t n) {
      if (STAGE - used < n) flush();
      memset(r->stage_ + used, 0xFF, n);
      used += n;
    }
    void printf(const char *fmt, ...) __attribute__((format(printf, 2, 3))) {
      for (int attempt = 0; attempt < 2 && !failed; attempt++) {
        va_list ap;
        va_start(ap, fmt);
        int n = vsnprintf(r->stage_ + used, STAGE - used, fmt, ap);
        va_end(ap);
        if (n >= 0 && static_cast<size_t>(n) < STAGE - used) {
          used += n;
          return;
        }
        if (n < 0 || used == 0) break;
        flush();
      }
      failed = true;
    }
  };

  static const char *b(bool v) { return v ? "true" : "false"; }

  /** `nan` and `inf` aren't JSON: one would make the whole trailer unreadable. */
  static void num(Cursor &w, const char *key, float v) {
    if (std::isfinite(v)) w.printf("\"%s\":%.9g", key, v);
    else w.printf("\"%s\":null", key);
  }

  void trailer_(Cursor &w, const WeightBuffer &buf, const BlobEnd &e, const BlobConfig &c) const {
    if (e.hold) {
      w.printf("%s", HELD_HEAD);
      w.unwritten(2 * VISIT_TIME_FIELD);
    } else {
      w.printf("{\"id\":%lld,\"ended\":%lld,\"clock_valid\":%s,", static_cast<long long>(e.id),
               static_cast<long long>(e.ended), b(e.clock_valid));
    }
    w.printf("\"duration\":%d,\"samples\":%d,\"stored\":%d,\"long_enough\":%s,\"continued\":%s,\"silent\":%s,",
             e.duration_s, e.samples, buf.count(), b(e.long_enough), b(e.continued), b(e.silent));

    w.printf("\"drops\":[");
    for (int i = 0; i < drop_count_; i++)
      w.printf(i ? ",[%d,%u]" : "[%d,%u]", drops_[i].index, static_cast<unsigned>(drops_[i].gap_ms));
    w.printf("],\"drops_overflow\":%s,", b(drops_overflow_));

    w.printf("\"zones\":[");
    for (int i = 0; i < buf.zone_count(); i++) {
      const ZoneEntry &z = buf.zone(i);
      w.printf(i ? ",[%d,%.9g,%d]" : "[%d,%.9g,%d]", z.start, z.baseline_g, static_cast<int>(z.scale));
    }
    w.printf("],");

    if (e.visit) {
      const StateResult &v = *e.visit;
      w.printf("\"visit\":{\"cat_weight\":%.9g,\"cat_weight_avg\":%.9g,\"weight_method\":\"%s\","
               "\"waste_weight\":%.9g,\"type\":\"%s\",\"cat\":%d,\"periods\":[",
               v.cat_weight, v.cat_weight_avg, weight_method_str(v.weight_method), v.waste_weight,
               elimination_type_str(v.elimination_type), v.detected_cat);
      for (int i = 0; i < v.period_count; i++) {
        const StatePeriod &p = v.periods[i];
        w.printf(i ? ",[\"%s\",%d,%d,%.9g]" : "[\"%s\",%d,%d,%.9g]", analyzer_state_str(p.state), p.start,
                 p.end, p.std_dev);
      }
      w.printf("]},");
    } else {
      w.printf("\"visit\":null,");
    }

    const BoxEvent &bx = *e.box;
    w.printf("\"box\":{\"kind\":\"%s\",\"level\":%.9g,\"added\":%.9g,\"box\":%.9g,"
             "\"zero_valid\":%s,\"zero\":%.9g,\"absent\":%s,\"scooped\":%s,\"lid_off\":%s,\"lid_delta\":%.9g,\"lid_healed\":%s,\"low_end\":%s,\"recovered_g\":%.9g},",
             box_event_str(bx.kind), bx.level_g, bx.litter_added_g, bx.box_measured_g, b(bx.zero_valid),
             bx.zero_error_g, b(bx.absent), b(bx.scooped), b(bx.lid_off), bx.lid_delta_g,
             b(bx.lid_healed), b(e.low_end), e.recovered_g);

    w.printf("\"config\":{\"cat_weights\":[");
    for (int i = 0; i < SA_MAX_CATS; i++) w.printf(i ? ",%.9g" : "%.9g", c.cat_weights_kg[i]);
    w.printf("],\"cats\":[");
    for (int i = 0; i < SA_MAX_CATS; i++) w.printf(i ? ",\"%s\"" : "\"%s\"", c.cat_names[i] ? c.cat_names[i] : "");
    w.printf("],\"sd_threshold\":%.9g,\"tare\":%.9g,\"auto_tare\":%.9g,\"spike\":%.9g,"
             "\"vibration\":%.9g,\"activity_off\":%d,\"timeout\":%d,",
             c.sd_threshold_g, c.tare_kg, c.auto_tare_kg, c.spike_threshold_kg, c.vibration_threshold_kg,
             c.activity_off_s, c.event_timeout_s);
    w.printf("\"box\":{\"box_g\":%.9g,\"off_tol\":%.9g,\"empty_tol\":%.9g,\"lift\":%.9g,"
             "\"return_tol\":%.9g,\"top_up_min\":%.9g,\"scoop_min\":%.9g,\"scoop_min_s\":%d,"
             "\"settle_s\":%d,\"lid_g\":%.9g,\"lid_tol\":%.9g",
             c.box.box_g, c.box.off_tol_g, c.box.empty_tol_g, c.box.lift_g, c.box.return_tol_g,
             c.box.top_up_min_g, c.box.scoop_min_g, c.box.scoop_min_s, c.box.settle_s, c.box.lid_g,
             c.box.lid_tol_g);
    if (c.box.dig_s > 0) w.printf(",\"dig_s\":%d", c.box.dig_s);
    w.printf("}},");

    const BlobCalibration &cal = c.calibration;
    w.printf("\"calibration\":{");
    num(w, "coefficient", cal.coefficient);
    w.printf(",");
    num(w, "tare", cal.tare);
    if (cal.at > 0) w.printf(",\"at\":%lld,", static_cast<long long>(cal.at));
    else w.printf(",\"at\":null,");
    num(w, "zero_drift", cal.zero_drift_g);
    if (cal.trims) {
      w.printf(",\"trims\":[");
      for (int i = 0; i < cal.trim_count; i++) w.printf(i ? ",%.9g" : "%.9g", cal.trims[i]);
      w.printf("]");
    }
    w.printf("},");

    w.printf("\"fw\":{\"project\":\"%s\",\"version\":\"%s\",\"build\":\"%s\"}}", e.project, e.version, e.build);
  }

  time_t id_ = 0;
  char stage_[STAGE];
  SampleDrop drops_[MAX_DROPS];
  int drop_count_ = 0;
  bool drops_overflow_ = false;
  uint32_t last_ms_ = 0;
};

inline VisitRecorder &get_visit_recorder() {
  static VisitRecorder instance;
  return instance;
}

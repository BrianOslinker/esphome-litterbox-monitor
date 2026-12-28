#pragma once
// The time of a visit that ended before the box knew the time.
//
// Its trailer leaves two fields unwritten on flash, after `"clock_valid":`.
// Once the time is known the first gets it and the second becomes spaces; for
// a visit given up it is the other way round. Flash can only clear bits, so a
// half-written field must still be able to become spaces: every character in
// a field has bit 5 set. The underscore in clock_valid has not, which is why
// that name stands in front of them.
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

static const size_t VISIT_TIME_FIELD = 64;

/** `valid`,"id":…,"ended":…, padded with spaces. Without a valid time both are 0. */
inline void visit_time_field(char out[VISIT_TIME_FIELD], int64_t id, int64_t ended, bool valid) {
  char text[VISIT_TIME_FIELD + 1];
  int n = snprintf(text, sizeof(text), "%s,\"id\":%" PRId64 ",\"ended\":%" PRId64 ",", valid ? "true" : "false",
                   valid ? id : 0, valid ? ended : 0);
  memset(out, ' ', VISIT_TIME_FIELD);
  memcpy(out, text, n);
}

struct VisitClock {
  bool valid;
  int64_t now_s;
  uint64_t up_ms;  // running time, never set back
};

struct HeldVisit {
  uint32_t gap;  // where the fields start in the frame: VisitRecorder::time_gap()
  uint64_t ended_up_ms;
  int32_t duration_s;
};

/**
 * Whether Wi-Fi's own restart, after 15 min offline, has to wait. A restart
 * loses a visit still going on and the time of a held one. It is also the only
 * way out if Wi-Fi itself is stuck, so held visits put it off for no longer
 * than `limit_ms` of one outage, however many more come.
 */
class RestartHold {
 public:
  explicit RestartHold(uint64_t limit_ms) : limit_ms_(limit_ms) {}
  bool needed(bool online, bool visit_open, int held, uint64_t up_ms) {
    if (online) last_online_ms_ = up_ms;
    return visit_open || (held > 0 && up_ms - last_online_ms_ < limit_ms_);
  }

 private:
  uint64_t limit_ms_, last_online_ms_{0};
};

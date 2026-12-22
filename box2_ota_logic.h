#pragma once
// Box 2: undoing a bad update. The decisions and the flash record, free of
// ESP-IDF so they run on the Mac (tools/box2/host_test). components/box2_ota
// does the work.
//
// A new image starts "on trial": the bootloader boots it once, and any reset
// before it is accepted brings the previous image back. It accepts itself once
// Wi-Fi, the broker and the scale have all worked, or goes back after 3 minutes.
//
// The record in flash is how the image that is running afterwards knows what
// happened. Both images read and write it, so its layout only ever grows at
// the end, and the numbers of the states and reasons never change.

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace box2 {

// ---------------------------------------------------------------- on trial

/** The running image has not been accepted yet. Set before the wake check runs. */
inline std::atomic<bool> &on_trial() {
  static std::atomic<bool> t{false};
  return t;
}

/** Every way into deep sleep asks this first: a trial ends in a verdict, never in sleep. */
inline bool may_sleep() { return !on_trial().load(); }

// ---------------------------------------------------------------- self-test

enum class Reason : uint8_t {
  NONE = 0,
  BUSY = 1,
  BATTERY = 2,
  DOWNLOAD = 3,
  CHECKSUM = 4,
  CRASH = 5,
  WIFI = 6,
  BROKER = 7,
  SCALE = 8,
};
static const uint8_t REASONS = 9;

/** As the check-in's ota_reason; null = none. */
inline const char *reason_str(Reason r) {
  static const char *const S[REASONS] = {nullptr, "busy",  "battery", "download", "checksum",
                                         "crash", "wifi", "broker",  "scale"};
  return static_cast<uint8_t>(r) < REASONS ? S[static_cast<uint8_t>(r)] : nullptr;
}

/** What has worked since this image started. */
struct SelfTest {
  bool wifi, broker, scale;
};

enum class Verdict : uint8_t { WAIT, ACCEPT, GO_BACK };

static const uint32_t SELF_TEST_LIMIT_MS = 180000;

inline Verdict judge(const SelfTest &t, uint32_t elapsed_ms) {
  if (t.wifi && t.broker && t.scale) return Verdict::ACCEPT;
  return elapsed_ms >= SELF_TEST_LIMIT_MS ? Verdict::GO_BACK : Verdict::WAIT;
}

inline Reason first_missing(const SelfTest &t) {
  if (!t.wifi) return Reason::WIFI;
  if (!t.broker) return Reason::BROKER;
  return t.scale ? Reason::NONE : Reason::SCALE;
}

// The range litterbox-2.yaml accepts readings in (hx711_value's filter).
static const float SCALE_MIN_KG = -20.0f, SCALE_MAX_KG = 40.0f;

/** Is this calibration coefficient (counts per kg) a real one? 1 is the setting's first value. */
inline bool calibrated(float coef) { return std::isfinite(coef) && coef != 0.0f && coef != 1.0f; }

/**
 * Do four fresh readings (counts) look like a working scale? No cell at an end
 * of the HX711's range, and the trimmed total within the scale's range. On a
 * scale that was never calibrated the total means nothing yet, so only the
 * cells count. If this box was calibrated and this image doesn't see it, it has
 * lost a setting the old image still has, and would never sleep.
 */
inline bool scale_plausible(const int32_t (&raw)[4], float total, float cal_tare, float cal_coef, bool was_calibrated) {
  for (int32_t r : raw)
    if (r >= 0x7FFFFF || r <= -0x800000) return false;
  if (!calibrated(cal_coef)) return !was_calibrated;
  float kg = (total - cal_tare) / cal_coef;
  return kg >= SCALE_MIN_KG && kg <= SCALE_MAX_KG;  // false for NAN
}

// ---------------------------------------------------------------- the record

enum class OtaState : uint8_t {
  NONE = 0,
  INSTALLING = 1,  // written; the next start should be `build`, on trial
  TRIAL = 2,       // `build` has started on trial; `reason` set = it is about to go back
  INSTALLED = 3,
  WENT_BACK = 4,
  NOT_YET = 5,
  FAILED = 6,
};
static const uint8_t OTA_STATES = 7;

/** As the check-in's ota_result; null while there is no result. */
inline const char *result_str(OtaState s) {
  switch (s) {
    case OtaState::INSTALLED: return "installed";
    case OtaState::WENT_BACK: return "went_back";
    case OtaState::NOT_YET: return "not_yet";
    case OtaState::FAILED: return "failed";
    default: return nullptr;
  }
}

static const uint8_t RECORD_VERSION = 1;
/** Bytes in the first version of the record: what every image can count on. Never changes. */
static const size_t RECORD_V1_SIZE = 32;
/** No version may grow past this: older images have room for so much. */
static const size_t RECORD_MAX_SIZE = 128;

/**
 * The last update, as stored in flash. Bytes only, so there is no padding. A
 * later version adds fields at the end, each with a default that means "written
 * by an image that didn't know this field".
 */
struct OtaRecord {
  uint8_t version = RECORD_VERSION;
  OtaState state = OtaState::NONE;
  Reason reason = Reason::NONE;
  uint8_t tries = 0;         // download tries for `send` (Task 10)
  char send[9] = {};         // the app's id for this update; empty = installed by hand
  char build[9] = {};        // the build being installed: first 8 hex of its ELF SHA-256
  char over_send[9] = {};    // the last send that is over, however it ended: never installed again
  uint8_t flags = 0;         // see below; the other bits are kept as they are
  // How `over_send` ended. Kept apart from state and reason: those move on when
  // another build is installed by hand, while its notice may still be there.
  OtaState over_state = OtaState::NONE;
  Reason over_reason = Reason::NONE;

  static const uint8_t CALIBRATED = 1;
  /** An accepted image has seen this box calibrated. */
  bool was_calibrated() const { return flags & CALIBRATED; }
  void set_calibrated(bool yes) { flags = yes ? flags | CALIBRATED : flags & ~CALIBRATED; }

  const char *send_or_null() const { return send[0] ? send : nullptr; }
  bool operator==(const OtaRecord &o) const { return memcmp(this, &o, sizeof(o)) == 0; }
  bool operator!=(const OtaRecord &o) const { return !(*this == o); }
};
static_assert(offsetof(OtaRecord, flags) + sizeof(OtaRecord::flags) == RECORD_V1_SIZE,
              "the other image reads this layout: only add fields at the end");
static_assert(sizeof(OtaRecord) <= RECORD_MAX_SIZE, "older images can't load this");

/** Copies an id of up to 8 characters; the rest is zeroed, so records compare bytewise. */
inline void set_id(char (&to)[9], const char *from) {
  char id[9] = {};
  for (int i = 0; i < 8 && from[i]; i++) id[i] = from[i];
  memcpy(to, id, sizeof(id));
}

/** Do these stored bytes hold a record, of this version or a later one? */
inline bool is_record(const uint8_t *data, size_t len) {
  return len >= RECORD_V1_SIZE && data[0] != 0 && data[0] != 0xFF;
}

/**
 * The record from its stored bytes, whichever image wrote them: fields it
 * didn't have keep their defaults, fields this image doesn't know are left out.
 * Blank if the bytes aren't a record. (R: a longer record, in the host test.)
 */
template<class R = OtaRecord> R read_record(const uint8_t *data, size_t len) {
  R r;
  if (!is_record(data, len)) return r;
  memcpy(static_cast<void *>(&r), data, len < sizeof(r) ? len : sizeof(r));
  if (static_cast<uint8_t>(r.state) >= OTA_STATES) r.state = OtaState::NONE;
  if (static_cast<uint8_t>(r.reason) >= REASONS) r.reason = Reason::NONE;
  if (static_cast<uint8_t>(r.over_state) >= OTA_STATES) r.over_state = OtaState::NONE;
  if (static_cast<uint8_t>(r.over_reason) >= REASONS) r.over_reason = Reason::NONE;
  r.send[8] = r.build[8] = r.over_send[8] = '\0';
  return r;
}

/** The stored bytes, kept whole so that a later image's extra fields survive our writes. */
struct RecordBlob {
  uint8_t data[RECORD_MAX_SIZE] = {};
  size_t len = 0;

  OtaRecord get() const { return read_record(this->data, this->len); }
  /** Takes the record in; false if that changes nothing, so there is nothing to write. */
  bool put(const OtaRecord &r) {
    if (this->get() == r) return false;
    if (!is_record(this->data, this->len)) this->len = 0;
    memcpy(this->data, &r, sizeof(r));
    if (this->len < sizeof(r)) this->len = sizeof(r);
    return true;
  }
};

/** To save just before the boot slot is switched to `build` and the box restarts. */
inline OtaRecord installing(OtaRecord r, const char *send, const char *build) {
  r.state = OtaState::INSTALLING;
  r.reason = Reason::NONE;
  set_id(r.send, send);
  set_id(r.build, build);
  return r;
}

/** This is how `send` ended. Not remembered for a build installed by hand, which has none. */
inline OtaRecord over(OtaRecord r, OtaState state, Reason reason) {
  r.state = state;
  r.reason = reason;
  if (r.send[0]) {
    set_id(r.over_send, r.send);
    r.over_state = state;
    r.over_reason = reason;
  }
  return r;
}

/** The build on trial stays: it passed, or (with a reason) there is nothing to go back to. */
inline OtaRecord accepted(OtaRecord r, Reason reason) { return over(r, OtaState::INSTALLED, reason); }

/** What the bootloader has noted about the running image. */
enum class Image : uint8_t {
  SETTLED,  // accepted, or never on trial
  TRIAL,
  ABORTED,  // failed its trial, and runs again because the other slot has nothing that boots
};

enum class Start : uint8_t { NORMAL, TRIAL, GO_BACK };

/**
 * Brings the record up to date at the start of an image, and says what to do.
 * `running`: this build. `woke`: this start is a wake from deep sleep, not a
 * reset. Save the record if it changed.
 */
inline Start on_start(OtaRecord &r, const char *running, Image image, bool woke) {
  const bool same = strcmp(r.build, running) == 0;
  const bool open = r.state == OtaState::INSTALLING || r.state == OtaState::TRIAL;
  if (image == Image::TRIAL) {
    if (r.state == OtaState::TRIAL && same) {
      if (woke) return Start::TRIAL;
      // Any reset on trial should have brought the old image back. This box's
      // bootloader is from before undo was built in, so it is up to us.
      if (r.reason == Reason::NONE) r.reason = Reason::CRASH;
      return Start::GO_BACK;
    }
    // Another build was uploaded by hand while the app's was on trial.
    if (r.state == OtaState::TRIAL) r = accepted(r, r.reason);
    // Not the one that was noted: installed by hand.
    if (r.state != OtaState::INSTALLING || !same) r = installing(r, "", running);
    r.state = OtaState::TRIAL;
    return Start::TRIAL;
  }
  if (open && same && image == Image::ABORTED) {
    r = accepted(r, r.reason == Reason::NONE ? Reason::CRASH : r.reason);
  } else if (open && same && r.reason == Reason::NONE) {
    r = accepted(r, Reason::NONE);  // the power went before that was noted
  } else if (open) {
    r = over(r, OtaState::WENT_BACK, r.reason == Reason::NONE ? Reason::CRASH : r.reason);
  } else if (r.state == OtaState::INSTALLED && !same) {
    // Flashed over USB since: that result was about another build.
    r.state = OtaState::NONE;
    r.reason = Reason::NONE;
    set_id(r.send, "");
  }
  return Start::NORMAL;
}

}  // namespace box2

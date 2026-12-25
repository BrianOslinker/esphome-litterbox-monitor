#pragma once
// Battery box: collecting an update from the app, and undoing a bad one. The decisions
// and the flash record, free of ESP-IDF so they run on the Mac
// (tools/battery/host_test). components/battery_ota does the work.
//
// A new image starts "on trial": the bootloader boots it once, and any reset
// before it is accepted brings the previous image back. It accepts itself once
// Wi-Fi, the broker and the scale have all worked and it has run for a minute,
// or goes back after 3 minutes. Then it is "on probation": the third crash
// still brings the previous image back, until it has slept and been in touch. Not
// waking up counts as a crash.
//
// The record in flash is how the image that is running afterwards knows what
// happened. Both images read and write it, so its layout only ever grows at
// the end, and the numbers of the states and reasons never change.

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace battery {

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
/** An image that crashes a little later than its tests pass has to be caught too. */
static const uint32_t SELF_TEST_MIN_MS = 60000;

inline Verdict judge(const SelfTest &t, uint32_t elapsed_ms) {
  if (t.wifi && t.broker && t.scale) return elapsed_ms >= SELF_TEST_MIN_MS ? Verdict::ACCEPT : Verdict::WAIT;
  return elapsed_ms >= SELF_TEST_LIMIT_MS ? Verdict::GO_BACK : Verdict::WAIT;
}

inline Reason first_missing(const SelfTest &t) {
  if (!t.wifi) return Reason::WIFI;
  if (!t.broker) return Reason::BROKER;
  return t.scale ? Reason::NONE : Reason::SCALE;
}

// The range litterbox-battery.yaml accepts readings in (hx711_value's filter).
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
  uint8_t tries = 0;         // download tries for `send`
  char send[9] = {};         // the app's id for this update; empty = installed by hand
  char build[9] = {};        // the build being installed: first 8 hex of its ELF SHA-256
  char over_send[9] = {};    // the last send that is over, however it ended: never installed again
  uint8_t flags = 0;         // see below; the other bits are kept as they are
  // How `over_send` ended. Kept apart from state and reason: those move on when
  // another build is installed by hand, while its notice may still be there.
  OtaState over_state = OtaState::NONE;
  Reason over_reason = Reason::NONE;
  // Crashes left before `build`, accepted and running, is given up after all.
  // 0 = not on probation: it has proved itself, or there is nothing to go back to.
  uint8_t probation = 0;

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
  r.probation = 0;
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
static const uint8_t PROBATION_CRASHES = 3;
inline OtaRecord accepted(OtaRecord r, Reason reason) {
  r = over(r, OtaState::INSTALLED, reason);
  r.probation = reason == Reason::NONE ? PROBATION_CRASHES : 0;
  return r;
}

/** It has slept, checked the scale, woken up and reached the broker: the end of its probation. */
inline OtaRecord proven(OtaRecord r) {
  r.probation = 0;
  return r;
}

/** Is this the image on probation? The record can be about the one it replaced. */
inline bool on_probation(const OtaRecord &r, const char *running) {
  return r.state == OtaState::INSTALLED && r.probation > 0 && strcmp(r.build, running) == 0;
}

/** Download tries per send, one a wake. */
static const uint8_t MAX_TRIES = 3;

/** This try to collect `send` came to nothing; the last one ends it. */
inline OtaRecord try_failed(OtaRecord r, Reason reason) {
  if (r.tries >= MAX_TRIES) return over(r, OtaState::FAILED, reason);
  r.state = OtaState::NOT_YET;
  r.reason = reason;
  return r;
}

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
 * reset. `switched`: the boot slot has been set to the other image since the
 * last download began, so an open record's build has had its chance to run.
 * `crashed`: a crash or a hang caused this start. Save the record if it changed.
 */
inline Start on_start(OtaRecord &r, const char *running, Image image, bool woke, bool switched = true,
                      bool crashed = false) {
  const bool same = strcmp(r.build, running) == 0;
  const bool open = r.state == OtaState::INSTALLING || r.state == OtaState::TRIAL;
  if (image == Image::SETTLED && same && r.probation > 0) {
    // Already given up, but the power went before the boot slot was changed.
    if (r.state == OtaState::TRIAL && r.reason != Reason::NONE) return Start::GO_BACK;
    if (r.state == OtaState::INSTALLED) {
      if (!crashed) return Start::NORMAL;
      if (r.probation > 1) {
        r.probation--;
        return Start::NORMAL;
      }
      // As if it had failed its trial, which is what the previous image reports.
      r.state = OtaState::TRIAL;
      r.reason = Reason::CRASH;
      return Start::GO_BACK;
    }
  }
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
  } else if (r.state == OtaState::INSTALLING && !same && !switched) {
    r = try_failed(r, Reason::DOWNLOAD);  // the power went before it could be started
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

// ---------------------------------------------------------------- the app's notice

/** The update the app is holding for this box, from cmd/firmware. Checked by make_notice(). */
struct Notice {
  char send[9] = {};   // the app's id for this update
  char fw[9] = {};     // the build: first 8 hex of its ELF SHA-256
  uint32_t size = 0;   // bytes
  char md5[33] = {};
  char code[33] = {};  // the file's address is <app>/api/firmware/<code>. A secret: never log it.

  bool valid() const { return this->send[0] != '\0'; }
};

/** Copies exactly N - 1 hex digits, in lower case; false for anything else. */
template<size_t N> bool copy_hex(char (&to)[N], const char *from) {
  if (from == nullptr || strlen(from) != N - 1) return false;
  for (size_t i = 0; i < N - 1; i++) {
    const char c = from[i];
    if (c >= 'A' && c <= 'F') {
      to[i] = static_cast<char>(c - 'A' + 'a');
    } else if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) {
      to[i] = c;
    } else {
      return false;
    }
  }
  to[N - 1] = '\0';
  return true;
}

/** The notice from its fields (null = missing), or an invalid one if any of them is not as agreed. */
inline Notice make_notice(const char *send, const char *fw, uint32_t size, const char *md5, const char *code) {
  Notice n;
  n.size = size;
  const bool ok =
      size > 0 && copy_hex(n.send, send) && copy_hex(n.fw, fw) && copy_hex(n.md5, md5) && copy_hex(n.code, code);
  return ok ? n : Notice{};
}

enum class Held : uint8_t { YES, NO, UNKNOWN };

/**
 * Is the notice we go by still on the broker? The broker sends it again on every
 * connection, ahead of the echo of a token published after subscribing. `seen`
 * and `echo_heard` are about this connection; while there is none, or no echo
 * has come, the notice may have been withdrawn without our knowing.
 */
inline Held still_held(bool connected, bool seen, bool echo_heard) {
  if (!connected) return Held::UNKNOWN;
  if (seen) return Held::YES;
  return echo_heard ? Held::NO : Held::UNKNOWN;
}

// ---------------------------------------------------------------- install it?

static const float MIN_BATTERY_PCT = 25.0f, MIN_BATTERY_V = 3.6f;  // has to be above both

struct BoxState {
  bool on_trial;
  bool updating;       // somebody is uploading a firmware
  bool visit_open;     // or held open for the lid
  int visits_waiting;  // not confirmed by the broker
  bool near_empty;     // the scale works, is still, and reads what the empty box does
  float battery_pct, battery_v;  // NAN = the gauge doesn't answer
};

struct History {
  const OtaRecord &record;
  const char *running;  // this build
  uint32_t slot;        // bytes an app may take
  Reason this_wake;     // why this send's try on this wake came to nothing; NONE = not tried yet
};

enum class Action : uint8_t { IGNORE, NOT_YET, INSTALL };

struct Decision {
  Action action;
  OtaState result;  // to report for the notice's send; NONE = nothing to say yet
  Reason reason;
  bool operator==(const Decision &o) const {
    return this->action == o.action && this->result == o.result && this->reason == o.reason;
  }
};

inline Decision decide(const Notice &n, const BoxState &box, const History &h) {
  const OtaRecord &r = h.record;
  if (!n.valid() || n.size > h.slot) return {Action::IGNORE, OtaState::NONE, Reason::NONE};
  if (strcmp(n.fw, h.running) == 0) {
    // On trial, whether it stays is still open.
    if (box.on_trial) return {Action::IGNORE, OtaState::NONE, Reason::NONE};
    const bool ours = r.over_state == OtaState::INSTALLED && strcmp(n.send, r.over_send) == 0;
    return {Action::IGNORE, OtaState::INSTALLED, ours ? r.over_reason : Reason::NONE};
  }
  // The notice stays on the broker until the app has read how it ended.
  if (strcmp(n.send, r.over_send) == 0) return {Action::IGNORE, r.over_state, r.over_reason};
  // A try writes its own build into the record, and the crash count goes with it.
  if (on_probation(r, h.running)) return {Action::NOT_YET, OtaState::NOT_YET, Reason::BUSY};
  if (box.on_trial || box.updating || box.visit_open || box.visits_waiting > 0 || !box.near_empty)
    return {Action::NOT_YET, OtaState::NOT_YET, Reason::BUSY};
  if (!(box.battery_pct > MIN_BATTERY_PCT && box.battery_v > MIN_BATTERY_V))
    return {Action::NOT_YET, OtaState::NOT_YET, Reason::BATTERY};
  if (h.this_wake != Reason::NONE) return {Action::NOT_YET, OtaState::NOT_YET, h.this_wake};
  return {Action::INSTALL, OtaState::NONE, Reason::NONE};
}

static const uint32_t REPORT_EVERY_MS = 60000;

/**
 * A result has changed: send a check-in for it now? With the weight around the
 * limit it can change every second, so there is one a minute at most, except for
 * how an update ended and for another send. What is held back goes with a later
 * check-in, at the latest the one before sleeping. `last_ms` is the millis() of
 * the last one sent for a change, 0 = none yet.
 */
inline bool report_due(OtaState state, bool other_send, uint32_t now_ms, uint32_t last_ms) {
  if (state == OtaState::INSTALLED || state == OtaState::WENT_BACK || state == OtaState::FAILED) return true;
  return other_send || last_ms == 0 || now_ms - last_ms >= REPORT_EVERY_MS;
}

/**
 * The record for a try that is about to start: counted, and noted as failed
 * already. If the power goes or the box crashes during the download, that is
 * what the next start finds, and it is right.
 */
inline OtaRecord try_started(OtaRecord r, const Notice &n) {
  if (strcmp(r.send, n.send) != 0) r.tries = 0;
  if (r.tries < MAX_TRIES) r.tries++;
  set_id(r.send, n.send);
  set_id(r.build, n.fw);
  return try_failed(r, Reason::DOWNLOAD);
}

}  // namespace battery

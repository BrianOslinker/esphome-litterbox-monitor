#pragma once
// Battery box: deep-sleep polling around the unchanged visit logic.
//
// Every few seconds the chip wakes from deep sleep, powers the HX711 up, takes
// one reading at 80 SPS and compares it with the idle baseline. Nothing there:
// straight back to sleep, before ESPHome has set up anything else. Something
// there (confirmed by a second reading): the boot carries on into the full
// firmware, which runs the same visit logic as the mains box and goes back to sleep
// once the box is idle again (see litterbox-battery.yaml, sleep_check).
//
// Everything that must survive deep sleep lives in RTC memory (state()), which
// a power-on or reset clears; settings are copied in from the NVS-backed
// globals each time the firmware goes to sleep.
//
// Kept compatible with the planned ESP-IDF + ULP firmware (design C): same
// pins (all RTC-capable), same check (80 SPS, discard the first conversion,
// confirm before waking), same wake threshold and cold-offset handling.

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>

#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_ota_ops.h"
#include "esp_private/esp_clk.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "soc/rtc.h"

// Four HX711s, one per corner cell, on one PD_SCK (shared with the sensor).
#include "esphome/components/quad_hx711/quad_hx711_core.h"
// may_sleep(): no sleep while a new image is on trial.
#include "battery_ota_logic.h"

// With ESPHome's esp32_ulp in the configuration (litterbox-battery-ulp.yaml), the ULP
// makes the idle checks and the main CPU sleeps through them: see battery_ulp.h.
#ifdef CONFIG_ULP_COPROC_TYPE_RISCV
#define BATTERY_ULP 1
#else
#define BATTERY_ULP 0
#endif

namespace battery {

static const char *const TAG = "battery";

enum class Mode : uint8_t {
  CHECK = 0,        // idle check; never returned to the YAML (it sleeps instead)
  MAINTENANCE = 1,  // power-on, reset, BOOT button, uncalibrated: stay awake for setup
  VISIT = 2,        // the check saw a change: run the visit logic
  HEARTBEAT = 3,    // periodic: Wi-Fi up to report, then sleep
  WARMUP_TRACE = 4  // bench: log the cold-to-warm drift after a stretch of checks
};

inline const char *mode_str(Mode m) {
  switch (m) {
    case Mode::CHECK: return "check";
    case Mode::MAINTENANCE: return "maintenance";
    case Mode::VISIT: return "visit";
    case Mode::HEARTBEAT: return "heartbeat";
    case Mode::WARMUP_TRACE: return "warmup_trace";
  }
  return "?";
}

enum Outcome : uint8_t { OUT_IDLE = 0, OUT_WAKE = 1, OUT_FALSE = 2, OUT_TIMEOUT = 3, OUT_HEARTBEAT = 4, OUT_TRACE = 5, OUT_STEP = 6 };

// One per check, for the bench numbers.
struct Timing {
  uint32_t wake_us;   // RTC timer expiry -> this code running (ROM + bootloader + app init)
  uint32_t entry_us;  // esp_timer when this code started (its own clock; compare with wake_us)
  uint32_t ready_us;  // HX711 power-up -> first conversion ready (settle)
  uint32_t check_us;  // this code start -> decision (both conversions, maybe a confirm)
  float delta_g;      // reading minus the baseline
  uint8_t outcome;
};

struct Stats {
  uint32_t checks;
  uint32_t timeouts;   // no usable reading: an HX711 never became ready, or the total made no sense
  uint32_t late_reads;  // a sample discarded: a cell's DOUT low after the read
  uint32_t false_wakes;  // first reading over the threshold, confirm not
  uint32_t visit_wakes;
  uint32_t heartbeats;
  uint32_t slept;      // checks that went straight back to sleep (idle or false wake)
  uint64_t sum_awake_us;  // wake_us + time in this code, over `slept`
  uint32_t max_awake_us;
  uint32_t min_awake_us;
  uint64_t sum_wake_us;
  uint64_t sum_ready_us;
  uint64_t full_awake_ms;  // VISIT/HEARTBEAT/MAINTENANCE time awake
  uint32_t full_wakes;
};

static const int RING = 32;
static const uint32_t MAGIC = 0xB0C52009 + (BATTERY_ULP ? 0x02000000 : 0);  // bump when State changes

struct Settings {
  float cal_tare;        // counts at 0 kg (calibration_tare)
  float cal_coef;        // counts per kg (calibration_coefficient)
  uint32_t interval_ms;  // between checks
  float wake_g;          // wake threshold
  uint32_t heartbeat_s;
  uint16_t bench_log_every;  // 0 = off; else linger + log every Nth check
  bool sps80;            // drive RATE high for the check
  bool warmup_correction;
  float trim[quadhx::CH];  // per-cell multipliers (the sensor's trims)
};

#if BATTERY_ULP
struct UlpState {
  uint64_t asleep_us;    // esp_clk_rtc_time() when the main CPU last went to sleep
  uint32_t traps;        // the ULP hit an illegal instruction or access
  uint32_t silent;       // slept for some intervals, and it made no check or wasn't heard
  uint32_t timed_wakes;  // wakes in Stats::sum_wake_us
  uint32_t wrong;        // the main CPU's own reading didn't agree with the ULP's
  uint8_t failed;        // any of these since they last agreed; GIVE_UP_AFTER at once if not heard
  bool armed;            // it was started for this sleep
  uint8_t retries;       // times it was tried again after misreading
  uint64_t retry_us;     // esp_clk_rtc_time() from when it may be; 0 = never
};
#endif

struct State {
  uint32_t magic;
  Settings set;
  // Idle tracking, absolute grams (calibrated, un-tared), all from cold checks.
  float base_g;        // baseline of idle checks; NAN = none yet
  float warm_g;        // warm reading when the firmware last went to sleep
  float cold_off_g;    // learned: idle check minus warm level; NAN = not yet
  float learn_sum;
  uint16_t learn_n;
  bool learn_offset;  // this sleep follows a quiet check-in: its cold offset counts
  bool offset_sure;   // cold_off_g was learned in such a sleep
  uint32_t since_warm_ms;  // asleep and checking since the last warm level
  uint32_t since_hb_ms;
  uint32_t trace_after_ms;  // > 0: wake into WARMUP_TRACE this long after the last warm level
  // Wake timing
  uint64_t sleep_target_tick;  // RTC slow-clock tick the timer fires at
  uint64_t slept_at_tick;
  // Reports
  Stats st;
  Timing ring[RING];
  uint8_t ring_head;
  uint8_t ring_count;
  uint8_t last_mode;
  float last_check_g;
  float last_confirm_g;
  uint8_t missing_mask;  // cells that didn't answer on the last timeout (bit 0 = cell 1); 0 = total out of range
  uint8_t faults_in_row;  // checks without a usable reading, up to now
  bool fault_told;        // a wake has reported that; the next ones wait for the heartbeat
  int8_t step_n;       // checks in a row that read TRACK_G or more off, by less than wakes the box; < 0 = lighter
  uint8_t step_wakes;  // full wakes for that since the last check-in
#if BATTERY_ULP
  UlpState ulp;
#endif
};

inline State &state() {
  RTC_DATA_ATTR static State s;
  return s;
}

// Per boot (plain RAM).
struct Boot {
  Mode mode = Mode::MAINTENANCE;
  esp_sleep_wakeup_cause_t cause = ESP_SLEEP_WAKEUP_UNDEFINED;
  int64_t entry_us = 0;
  int64_t powerup_us = -1;  // esp_timer when the HX711 was powered up this boot
  uint32_t wake_us = 0;
  quadhx::Pins hx{GPIO_NUM_NC, {GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC}};
  gpio_num_t sck = GPIO_NUM_NC, rate = GPIO_NUM_NC, button = GPIO_NUM_NC;
  float wake_reading_g = NAN;
  float est_warm_g = NAN;  // drift-corrected warm level at wake, NAN if unknown
  bool step = false;       // VISIT: for a small change that lasts (STEP_CHECKS), not for one over the Wake Threshold
  bool visit_seen = false;  // a visit was open at some point in this wake
  bool step_from_start = false;  // ... there from the first check on
#if BATTERY_ULP
  uint32_t powered_before_us = 0;  // the ULP had the HX711s on this long before powerup_us
  bool ulp_checked = false;        // the ULP made checks in this sleep: State::last_check_g is its last
#endif
};

inline Boot &boot() {
  static Boot b;
  return b;
}

inline bool calibrated(const Settings &s) { return calibrated(s.cal_coef); }

/** The Wake Threshold setting, or `fallback_g` when it is unset (NAN) or too small to use. */
inline float wake_threshold(float set_g, float fallback_g) { return set_g >= 30.0f ? set_g : fallback_g; }

inline float counts_to_g(const Settings &s, float c) { return (c - s.cal_tare) / s.cal_coef * 1000.0f; }

inline uint32_t ticks_to_us(uint64_t ticks) {
  return static_cast<uint32_t>(rtc_time_slowclk_to_us(ticks, esp_clk_slowclk_cal_get()));
}

// ---------------------------------------------------------------- HX711

/**
 * Wait until all four cells have a conversion, clock them out together and
 * return the trimmed sum in counts. A sample a cell finished converting during
 * (DOUT low after the read) is dropped and the next one taken. false on timeout,
 * with the cells that never answered in state().missing_mask.
 */
inline bool hx_read(float *out, uint32_t timeout_us) {
  Boot &b = boot();
  State &s = state();
  int64_t t0 = esp_timer_get_time();
  uint8_t stuck = 0;  // cells whose DOUT was low after the last read
  for (;;) {
    uint8_t ready;
    while ((ready = quadhx::ready_mask(b.hx)) != quadhx::ALL) {
      if (esp_timer_get_time() - t0 > timeout_us) {
        s.missing_mask = stuck ? stuck : static_cast<uint8_t>(~ready & quadhx::ALL);
        return false;
      }
      // A tick at most: at 80 SPS a conversion is 12.5 ms, and the idle task
      // halts the CPU meanwhile instead of spinning.
      vTaskDelay(1);
    }
    int32_t raw[quadhx::CH];
    uint8_t late = 0;
    if (quadhx::read(b.hx, raw, &late) == quadhx::Read::OK) {
      *out = quadhx::weighted(raw, s.set.trim);
      return true;
    }
    s.st.late_reads++;
    stuck = late;
    // A DOUT that stays low after every read is a loose or shorted wire, not
    // timing: give up like a missing chip.
    if (esp_timer_get_time() - t0 > timeout_us) {
      s.missing_mask = late;
      return false;
    }
  }
}

inline void hx_power_down() {
  Boot &b = boot();
  gpio_set_level(b.sck, 1);
}

// ---------------------------------------------------------------- sleep

inline void push_timing(const Timing &t) {
  State &s = state();
  s.ring[s.ring_head] = t;
  s.ring_head = (s.ring_head + 1) % RING;
  if (s.ring_count < RING) s.ring_count++;
}

/**
 * Set by battery_ota while a new firmware is on probation: resets the chip after
 * so many ms, asleep or not, in case it doesn't wake up. Null otherwise.
 */
using SleepWatchdog = void (*)(uint32_t ms);
inline SleepWatchdog &sleep_watchdog() {
  static SleepWatchdog fn = nullptr;
  return fn;
}
/** Past the time to wake: the bootloader sets the watchdog anew within milliseconds of that. */
static const uint32_t SLEEP_WATCHDOG_SLACK_MS = 60000;

#if BATTERY_ULP
namespace ulp {
inline void sleep();  // battery_ulp.h
}
#endif

/**
 * Hold the HX711 off and sleep for `ms`. BOOT button (active low) wakes too.
 * Never returns.
 */
[[noreturn]] inline void enter_sleep(uint32_t ms) {
#if BATTERY_ULP
  ulp::sleep();  // comes back only if the ULP can't check
#endif
  Boot &b = boot();
  State &s = state();
  // PD_SCK high and held: the HX711 and the bridge excitation stay off while
  // the pins float. RTC pads keep their hold in deep sleep. RATE held at its
  // level too (a floating input on a powered chip draws current).
  gpio_set_level(b.sck, 1);
  gpio_hold_en(b.sck);
  if (b.rate != GPIO_NUM_NC) gpio_hold_en(b.rate);
  // RTC peripherals on: keeps the pad holds and the button's pull-up certain
  // (a few uA).
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
  if (b.button != GPIO_NUM_NC) {
    rtc_gpio_pullup_en(b.button);
    rtc_gpio_pulldown_dis(b.button);
    esp_sleep_enable_ext1_wakeup_io(1ULL << b.button, ESP_EXT1_WAKEUP_ANY_LOW);
  }
  esp_sleep_enable_timer_wakeup(static_cast<uint64_t>(ms) * 1000ULL);
  uint64_t now = rtc_time_get();
  s.slept_at_tick = now;
  s.sleep_target_tick = now + rtc_time_us_to_slowclk(static_cast<uint64_t>(ms) * 1000ULL, esp_clk_slowclk_cal_get());
  s.since_warm_ms += ms;
  s.since_hb_ms += ms;
  if (sleep_watchdog() != nullptr) sleep_watchdog()(ms + ms / 4 + SLEEP_WATCHDOG_SLACK_MS);
  esp_deep_sleep_start();
}

// ---------------------------------------------------------------- reports

inline void log_ring(int n) {
  State &s = state();
  if (n > s.ring_count) n = s.ring_count;
  static const char *const out_str[] = {"idle", "WAKE", "false", "timeout", "hb", "trace", "STEP"};
  for (int i = n; i >= 1; i--) {
    const Timing &t = s.ring[(s.ring_head + RING - i) % RING];
    ESP_LOGI(TAG, "check -%02d: wake %5.1f ms, app start %5.1f ms, settle %5.1f ms, in app %5.1f ms, delta %+7.1f g, %s",
             i, t.wake_us / 1000.0f, t.entry_us / 1000.0f, t.ready_us / 1000.0f, t.check_us / 1000.0f, t.delta_g,
             t.outcome < 7 ? out_str[t.outcome] : "?");
  }
}

/** How many wakes Stats::sum_wake_us adds up. Without the ULP every check is one. */
inline uint32_t timed_wakes(const State &s) {
#if BATTERY_ULP
  return s.ulp.timed_wakes;
#else
  return s.st.checks;
#endif
}

/** One-line summary since the counters were last cleared (≤ 255 chars for a text sensor). */
inline void summary(char *buf, size_t len) {
  State &s = state();
  const Stats &st = s.st;
  uint32_t idle = st.slept;
  float avg_awake = idle ? st.sum_awake_us / 1000.0f / idle : NAN;
  float avg_wake = timed_wakes(s) ? st.sum_wake_us / 1000.0f / timed_wakes(s) : NAN;
  float avg_ready = st.checks ? st.sum_ready_us / 1000.0f / st.checks : NAN;
  snprintf(buf, len,
           "%u checks: awake %.1f ms avg (%.1f-%.1f), boot %.1f, settle %.1f; %u wakes, %u false, %u timeouts "
           "(cells 0x%X), %u late; %u hb; full wakes %u, %.0f s; base %.1f g, cold off %.1f g",
           (unsigned) st.checks, avg_awake, st.min_awake_us / 1000.0f, st.max_awake_us / 1000.0f, avg_wake, avg_ready,
           (unsigned) st.visit_wakes, (unsigned) st.false_wakes, (unsigned) st.timeouts, (unsigned) s.missing_mask,
           (unsigned) st.late_reads, (unsigned) st.heartbeats,
           (unsigned) st.full_wakes, st.full_awake_ms / 1000.0f, s.base_g, s.cold_off_g);
}

inline void clear_stats() {
  State &s = state();
  memset(&s.st, 0, sizeof(s.st));
  s.st.min_awake_us = UINT32_MAX;
  s.ring_count = 0;
  s.ring_head = 0;
#if BATTERY_ULP
  s.ulp.traps = s.ulp.silent = s.ulp.wrong = s.ulp.timed_wakes = 0;
#endif
}

// ---------------------------------------------------------------- warm-up

/**
 * How much heavier the scale reads `t_s` after the HX711 powered up, as a share
 * of the full cold offset. The mains box's curve (docs/BATTERY-TUNING-NOTES.md,
 * "Warm-up"); this box's own still has to be measured: WARMUP_TRACE.
 */
inline float warmup_share(float t_s) {
  static const float T[] = {0.0f, 5.0f, 20.0f, 45.0f, 60.0f};
  static const float F[] = {1.0f, 0.43f, 0.21f, 0.05f, 0.0f};
  if (t_s <= 0.0f) return 1.0f;
  for (int i = 1; i < 5; i++)
    if (t_s < T[i]) return F[i - 1] + (F[i] - F[i - 1]) * (t_s - T[i - 1]) / (T[i] - T[i - 1]);
  return 0.0f;
}

/** Grams to subtract from a reading taken now (0 when off, unknown or warm). */
inline float warmup_correction_g() {
  State &s = state();
  Boot &b = boot();
  if (!s.set.warmup_correction || std::isnan(s.cold_off_g) || b.powerup_us < 0) return 0.0f;
  if (b.mode == Mode::WARMUP_TRACE) return 0.0f;
  int64_t on_us = esp_timer_get_time() - b.powerup_us;
#if BATTERY_ULP
  on_us += b.powered_before_us;
#endif
  return s.cold_off_g * warmup_share(on_us / 1e6f);
}

// ---------------------------------------------------------------- the check

struct Pins {
  int dout[quadhx::CH];  // cell 1..4
  int sck, rate, button;     // one PD_SCK and one RATE line for all four chips
};

/** Settle + one conversion's slack: 50 ms at 80 SPS, 400 ms at 10 SPS (no RATE mod). */
static const uint32_t READY_TIMEOUT_US = 600000;
// Learn the cold offset this long after the warm level was taken: the mains box's
// offset grew for about a minute after power-down (+7 g at 5 s, +13 g at 1 min).
static const uint32_t LEARN_AFTER_MS = 90000;
static const uint16_t LEARN_N = 8;
// Idle checks within this of the baseline move it (slow temperature drift).
static const float TRACK_G = 30.0f;
static constexpr float TRACK_ALPHA = 0.2f;
// The drift-corrected warm level is trusted this far from the last warm one. After a
// heavy cat it sank 46 g; past the limit the zero is wrong by all of it.
static const float DRIFT_MAX_G = 100.0f;
// A change too small to wake the box at once (a small scoop) does so once it has
// lasted this many checks: until it is judged, the next visit is measured from
// the wrong level.
static const int STEP_CHECKS = 6;
// ... at most this often between two check-ins. A full wake takes minutes, and a
// scale that never settles would empty the battery.
static const int STEP_WAKES = 2;
// A scale that gives no reading this many checks in a row is checked less
// often: waiting for the cells takes 0.6 s, against some 50 ms normally.
static const uint8_t FAULTS_SLOW = 3;
static const uint32_t FAULT_INTERVAL_MS = 60000;

/**
 * Is this change in counts from `kg` a calibration? Pressing Calibrate Scale
 * again without the weight on measures only noise; a real cell gives tens of
 * thousands of counts per kg.
 */
inline bool plausible_coef(float coef) { return std::isfinite(coef) && fabsf(coef) > 1000.0f; }

inline bool in_scale_range(float g) { return g >= SCALE_MIN_KG * 1000.0f && g <= SCALE_MAX_KG * 1000.0f; }

/**
 * Where the box would read now if it were warm: the last warm level, moved by
 * the drift the idle checks have seen since. NAN if unknown.
 */
inline float drift_corrected_warm_g(const State &s) {
  if (std::isnan(s.warm_g)) return NAN;
  if (s.learn_n >= LEARN_N && !std::isnan(s.cold_off_g) && !std::isnan(s.base_g)) {
    float est = s.base_g - s.cold_off_g;
    if (fabsf(est - s.warm_g) < DRIFT_MAX_G) return est;
  }
  return s.warm_g;
}

/**
 * LEARN_N checks against the warm level are in: is their mean the cold offset?
 * For hours after a visit the level may still sink, which would pass for one
 * (docs/BATTERY-TUNING-NOTES.md). Until a quiet sleep has given one, any will do.
 */
inline void learned_offset(State &s) {
  if (!s.learn_offset && s.offset_sure) return;
  s.cold_off_g = s.learn_sum / LEARN_N;
  s.offset_sure = s.learn_offset;
}

/** What an idle box should read now. NAN if unknown. */
inline float idle_ref_g(const State &s) {
  if (!std::isnan(s.base_g) || std::isnan(s.warm_g)) return s.base_g;
  return s.warm_g + (std::isnan(s.cold_off_g) ? 0.0f : s.cold_off_g);
}

/** May a small change that lasts wake the box? A full wake would warm the cells while the warm-up trace waits. */
inline bool step_may_wake(const State &s) { return s.step_wakes < STEP_WAKES && s.trace_after_ms == 0; }

/** This wake is for such a change. */
inline void woke_for_step() {
  Boot &b = boot();
  State &s = state();
  b.step = true;
  b.step_from_start = std::isnan(s.base_g);
  s.step_wakes++;
}

#if BATTERY_ULP
}  // namespace battery
#include "battery_ulp.h"
namespace battery {
#endif

/**
 * Called first thing at boot. Decides the mode; on an idle check it goes
 * straight back to sleep and never returns.
 */
inline Mode early_check(const Pins &p) {
  Boot &b = boot();
  State &s = state();
  b.entry_us = esp_timer_get_time();
  uint64_t tick_now = rtc_time_get();
  b.sck = static_cast<gpio_num_t>(p.sck);
  b.hx.sck = b.sck;
  for (int c = 0; c < quadhx::CH; c++) b.hx.dout[c] = static_cast<gpio_num_t>(p.dout[c]);
  b.rate = p.rate >= 0 ? static_cast<gpio_num_t>(p.rate) : GPIO_NUM_NC;
  b.button = p.button >= 0 ? static_cast<gpio_num_t>(p.button) : GPIO_NUM_NC;
  b.cause = esp_sleep_get_wakeup_cause();
  bool valid = s.magic == MAGIC;
  bool timer_wake = b.cause == ESP_SLEEP_WAKEUP_TIMER;
  int sck_level = 1;

#if BATTERY_ULP
  // The ULP first, before anything touches its pins. It may have been cut off in
  // the middle of a reading, with PD_SCK at either level: held while the pin
  // changes hands. After a wake by the ULP the HX711s are on, and stay on.
  ulp::stop();
  const bool by_ulp = valid && s.ulp.armed && b.cause != ESP_SLEEP_WAKEUP_UNDEFINED;
  ulp::Woke woke = ulp::Woke::NOTHING;
  if (by_ulp) {
    timer_wake = b.cause != ESP_SLEEP_WAKEUP_EXT1;
    if (b.cause == ESP_SLEEP_WAKEUP_TIMER && tick_now >= s.sleep_target_tick)
      b.wake_us = ticks_to_us(tick_now - s.sleep_target_tick);
    woke = ulp::collect(tick_now);
    s.sleep_target_tick = 0;  // b.wake_us is known
    if (woke != ulp::Woke::NOTHING) sck_level = 0;
  }
  gpio_hold_en(b.sck);
#endif

  // Let go of the pins held through sleep, at the levels they had.
  gpio_config_t out = {};
  out.pin_bit_mask = (1ULL << b.sck) | (b.rate != GPIO_NUM_NC ? 1ULL << b.rate : 0);
  out.mode = GPIO_MODE_OUTPUT;
  gpio_set_level(b.sck, sck_level);
  gpio_config(&out);
  gpio_hold_dis(b.sck);
  if (b.rate != GPIO_NUM_NC) gpio_hold_dis(b.rate);
#if BATTERY_ULP
  // Off for long enough to start afresh: the ULP may have been in the middle of a reading.
  if (sck_level == 1) esp_rom_delay_us(100);
#endif
  gpio_config_t in = {};
  for (int c = 0; c < quadhx::CH; c++) in.pin_bit_mask |= 1ULL << b.hx.dout[c];
  in.mode = GPIO_MODE_INPUT;
  gpio_config(&in);
  if (b.button != GPIO_NUM_NC) rtc_gpio_deinit(b.button);

  if (!valid) {
    memset(&s, 0, sizeof(s));
    s.magic = MAGIC;
    s.base_g = s.warm_g = s.cold_off_g = s.last_check_g = s.last_confirm_g = NAN;
    clear_stats();
  }
  if (timer_wake && valid && s.sleep_target_tick && tick_now >= s.sleep_target_tick)
    b.wake_us = ticks_to_us(tick_now - s.sleep_target_tick);

  if (!timer_wake || !valid || !calibrated(s.set) || !may_sleep()) {
    // Power-on, reset, BOOT button, first boot, on trial: stay up for setup. The HX711
    // comes up with the rest of the firmware.
    b.mode = Mode::MAINTENANCE;
    gpio_set_level(b.sck, 0);
    b.powerup_us = esp_timer_get_time();
    s.last_mode = static_cast<uint8_t>(b.mode);
    return b.mode;
  }

#if BATTERY_ULP
  s.ulp.timed_wakes++;
  if (woke != ulp::Woke::NOTHING && ulp::second_look(woke)) {
    // The ULP has made the check and confirmed it, and we see it too. The HX711s have been on since.
    s.st.sum_wake_us += b.wake_us;
    b.powerup_us = b.entry_us;
    b.est_warm_g = drift_corrected_warm_g(s);
    if (woke == ulp::Woke::STEP) woke_for_step();
    if (woke != ulp::Woke::FAULT) s.st.visit_wakes++;
    b.mode = woke != ulp::Woke::FAULT ? Mode::VISIT : Mode::HEARTBEAT;
    s.last_mode = static_cast<uint8_t>(b.mode);
    return b.mode;
  }
#endif

  Timing t = {};
  t.wake_us = b.wake_us;
  t.entry_us = static_cast<uint32_t>(b.entry_us);
  if (b.rate != GPIO_NUM_NC) gpio_set_level(b.rate, s.set.sps80 ? 1 : 0);
  gpio_set_level(b.sck, 0);  // power up
  b.powerup_us = esp_timer_get_time();
  float c1 = 0, c2 = 0, c3 = 0;
  bool ok = hx_read(&c1, READY_TIMEOUT_US);
  t.ready_us = static_cast<uint32_t>(esp_timer_get_time() - b.powerup_us);
  ok = ok && hx_read(&c2, READY_TIMEOUT_US);  // the first conversion is discarded
  float g = ok ? counts_to_g(s.set, c2) : NAN;
  if (ok && !in_scale_range(g)) {
    // A cell with an open wire, or a glitch: only the next reading can tell.
    ok = hx_read(&c2, READY_TIMEOUT_US);
    if (ok) {
      g = counts_to_g(s.set, c2);
      ok = in_scale_range(g);
      if (!ok) s.missing_mask = 0;
    }
    if (!ok) g = NAN;
  }
  s.faults_in_row = ok ? 0 : s.faults_in_row < UINT8_MAX ? s.faults_in_row + 1 : UINT8_MAX;
#if BATTERY_ULP
  if (ok) ulp::compare(s.last_check_g, g);
#endif
  s.last_check_g = g;
  s.st.checks++;
  s.st.sum_wake_us += t.wake_us;
  s.st.sum_ready_us += t.ready_us;

  const float ref = idle_ref_g(s);
  float delta = std::isnan(ref) ? 0.0f : g - ref;
  t.delta_g = delta;

  Mode next = Mode::CHECK;
  if (!ok) {
    // No usable reading (wiring?): report it over Wi-Fi once, then sleep on
    // and leave the rest to the heartbeats. Staying up, or sending on every
    // check, would empty the battery in a day.
    t.outcome = OUT_TIMEOUT;
    s.st.timeouts++;
    if (!s.fault_told) next = Mode::HEARTBEAT;
    s.fault_told = true;
  } else if (std::isnan(ref)) {
    // Nothing to compare with yet: this reading is the baseline.
    s.base_g = g;
  } else if (fabsf(delta) >= s.set.wake_g) {
    // One glitched sample read -3046 g on the mains box: confirm before waking.
    s.step_n = 0;
    float g3 = hx_read(&c3, READY_TIMEOUT_US) ? counts_to_g(s.set, c3) : NAN;
    s.last_confirm_g = g3;
    float d3 = g3 - ref;
    if (!std::isnan(g3) && fabsf(d3) >= s.set.wake_g && (d3 > 0) == (delta > 0)) {
      next = Mode::VISIT;
      t.outcome = OUT_WAKE;
      s.st.visit_wakes++;
      b.wake_reading_g = g3;
    } else {
      t.outcome = OUT_FALSE;
      s.st.false_wakes++;
    }
  } else {
    // Idle. Follow slow drift, and learn the cold offset once it has built up.
    const bool near = fabsf(delta) < TRACK_G;
    if (std::isnan(s.base_g)) {
      // Not from a box that isn't where it was left: the offset learned from
      // that would be wrong. Unless the offset isn't known: it may be large.
      if (near || std::isnan(s.cold_off_g)) s.base_g = g;
    } else if (near) {
      s.base_g += TRACK_ALPHA * (g - s.base_g);
    }
    // Further off, check after check, to the same side: a small scoop or top-up.
    const int8_t side = delta > 0 ? 1 : -1;
    if (near) s.step_n = 0;
    else if (s.step_n * side <= 0) s.step_n = side;
    else if (abs(s.step_n) < STEP_CHECKS) s.step_n += side;
    if (abs(s.step_n) >= STEP_CHECKS && step_may_wake(s)) {
      next = Mode::VISIT;
      t.outcome = OUT_STEP;
      s.st.visit_wakes++;
      b.wake_reading_g = g;
      woke_for_step();
    }
    if (!std::isnan(s.warm_g) && s.since_warm_ms >= LEARN_AFTER_MS && s.learn_n < LEARN_N) {
      if (near) {
        s.learn_sum += g - s.warm_g;
        if (++s.learn_n == LEARN_N) learned_offset(s);
      } else {
        // Scooped or moved, by less than wakes the box: that is no offset.
        s.learn_sum = 0.0f;
        s.learn_n = 0;
      }
    }
  }

  // Drift-corrected warm level, for the visit's tare.
  b.est_warm_g = drift_corrected_warm_g(s);

  const bool trace_waits = ok && s.trace_after_ms > 0;
  if (next == Mode::CHECK && trace_waits && s.since_warm_ms >= s.trace_after_ms) {
    s.trace_after_ms = 0;
    next = Mode::WARMUP_TRACE;
    t.outcome = OUT_TRACE;
  }
  // Not while the trace waits: a full wake would warm up the cells.
  if (next == Mode::CHECK && !trace_waits && s.since_hb_ms >= s.set.heartbeat_s * 1000u) {
    next = Mode::HEARTBEAT;
    t.outcome = OUT_HEARTBEAT;
    s.st.heartbeats++;
    if (ok) s.fault_told = false;  // over: the next fault is news again
  }

  t.check_us = static_cast<uint32_t>(esp_timer_get_time() - b.entry_us);
  if (next == Mode::CHECK) {
    hx_power_down();
#if BATTERY_ULP
    if (ok && !by_ulp) {  // those figures are the ULP's
#else
    if (ok) {  // a timeout says nothing about how long a check takes
#endif
      uint32_t awake = t.wake_us + static_cast<uint32_t>(esp_timer_get_time() - b.entry_us);
      s.st.slept++;
      s.st.sum_awake_us += awake;
      if (awake > s.st.max_awake_us) s.st.max_awake_us = awake;
      if (awake < s.st.min_awake_us) s.st.min_awake_us = awake;
    }
  }
  push_timing(t);
  s.last_mode = static_cast<uint8_t>(next);

  if (next == Mode::CHECK) {
    if (s.set.bench_log_every && s.st.checks % s.set.bench_log_every == 0) {
      // Bench only: give the USB host time to find the port again, then log.
      // Not counted in the awake figures above.
      vTaskDelay(pdMS_TO_TICKS(1500));
      log_ring(s.set.bench_log_every < RING ? s.set.bench_log_every : RING);
      char buf[256];
      summary(buf, sizeof(buf));
      ESP_LOGI(TAG, "%s", buf);
      vTaskDelay(pdMS_TO_TICKS(100));
    }
    // enter_sleep() counts the sleep. At a 1 s interval the time awake adds up too.
    const uint32_t awake_ms = (t.wake_us + static_cast<uint32_t>(esp_timer_get_time() - b.entry_us)) / 1000;
    s.since_warm_ms += awake_ms;
    s.since_hb_ms += awake_ms;
    const bool slow = s.faults_in_row >= FAULTS_SLOW && s.set.interval_ms < FAULT_INTERVAL_MS;
    enter_sleep(slow ? FAULT_INTERVAL_MS : s.set.interval_ms);
  }
  b.mode = next;
  return next;
}

/**
 * The firmware is about to sleep after a full wake: store the settings it
 * holds in NVS and the warm level to learn the cold offset from.
 */
inline void before_sleep(const Settings &set, float warm_g) {
  State &s = state();
  Boot &b = boot();
  s.set = set;
  if (!std::isnan(warm_g)) {
    // A new warm level (readings awake are warm-up corrected): until LEARN_N
    // checks have been held against it, a visit's tare is this level (est_warm_g).
    s.warm_g = warm_g;
    s.base_g = NAN;
    // A check-in can come right after a visit, with the level still sinking.
    const bool settled = s.since_warm_ms >= 2 * LEARN_AFTER_MS;
    s.since_warm_ms = 0;
    s.learn_sum = 0.0f;
    s.learn_n = 0;
    // Off from the first check on: the offset is wrong, or it sank after a visit.
    if (b.step_from_start && (s.learn_offset || !s.offset_sure)) {
      s.cold_off_g = NAN;
      s.offset_sure = false;
    }
    s.learn_offset = b.mode == Mode::HEARTBEAT && !b.visit_seen && settled;
  }
  s.step_n = 0;
  s.missing_mask = 0;  // this wake has told; a cell still missing is found again
  if (b.mode != Mode::VISIT) s.step_wakes = 0;
  if (b.mode == Mode::HEARTBEAT) s.since_hb_ms = 0;
  s.st.full_wakes++;
  s.st.full_awake_ms += (esp_timer_get_time() - b.entry_us) / 1000;
}

/**
 * Milliseconds that keep counting through deep sleep; restart at power-on.
 * ESP-IDF's sum, not the RTC ticks times today's calibration: each boot measures
 * the slow clock again, and that would shift everything counted so far. An
 * update may still start it again (the sum lies in RTC memory).
 */
inline uint32_t now_ms() { return static_cast<uint32_t>(esp_clk_rtc_time() / 1000ULL); }

/** A time kept in flash that is later than now: the power was cut, and now_ms() began again. */
inline bool from_before_power_cut(uint32_t kept_ms, uint32_t now) { return kept_ms > now; }

// ---------------------------------------------------------------- staying up to send

/**
 * How long a wake stays up for the network: the grace counts from boot, or from
 * the last visit's event closing or being journaled if that is later, so a
 * visit that ends late still has time to be sent and confirmed.
 */
struct ShipGrace {
  uint32_t from_ms = 0;  // millis() the grace counts from
  int pending = 0;       // visits waiting, as last seen

  /** Call every second or so; true once the grace is over. */
  bool over(uint32_t now_ms, bool event_open, int visits_pending, uint32_t grace_ms) {
    if (event_open || visits_pending > pending) from_ms = now_ms;
    pending = visits_pending;
    return now_ms - from_ms >= grace_ms;
  }
};

// ---------------------------------------------------------------- may the scale be left alone?

/** What the scale shows while the box is awake. Everything but BUSY can end in sleep. */
enum class Rest : uint8_t {
  BUSY,    // a visit is open, or something moves or stands on the box
  EMPTY,   // reads its tare
  MOVED,   // off its tare with no visit to explain it: it happened asleep or unplugged
  KNOWN,   // the box is off the scale, as it was when this last went to sleep
  AWAY,    // the box is off the scale, and a visit on this wake has seen that
  SILENT,  // no usable reading
};

struct Scale {
  bool answers;     // all four cells, and the total makes sense
  bool visit_open;  // or held open for the lid
  bool active;      // movement, or enough weight for a cat
  bool judged;      // a visit has been open on this wake
  float off_g;      // from the tare
  float level_g;    // absolute
  float slept_at_g;  // absolute level when it last went to sleep, drift included; NAN = unknown
  bool box_absent = false;  // by the box tracker
};

/**
 * Judging a change ends with a new tare, except while the box is off the scale:
 * then the old one is kept for when it is put back. Further below the tare than
 * this, that may be so even if the box tracker sees a box. Anything else can be
 * judged again without going round in circles.
 */
static const float BOX_OFF_G = -500.0f;

/** `near_g`: how far apart two levels can be and still be the same. */
inline Rest rest_of(const Scale &s, float near_g) {
  if (!s.answers) return Rest::SILENT;  // what the last readings said means nothing now
  if (s.visit_open || s.active || std::isnan(s.off_g)) return Rest::BUSY;
  if (fabsf(s.off_g) < near_g) return Rest::EMPTY;
  if (s.off_g > BOX_OFF_G && !s.box_absent) return Rest::MOVED;
  if (fabsf(s.level_g - s.slept_at_g) < near_g) return Rest::KNOWN;  // false for NAN
  return s.judged ? Rest::AWAY : Rest::MOVED;
}

/** How long the scale has been at rest in the same way. */
class RestTimer {
 public:
  static const uint32_t HOLD_MS = 5000;
  /** The box may be back any minute, and what is done to it meanwhile is worth seeing. */
  static const uint32_t AWAY_MS = 30 * 60000;
  /** Cells that stop answering on a wake with a visit: the cat may still be inside. */
  static const uint32_t SILENT_VISIT_MS = 180000;

  /** Call every second or so; true once `rest` has lasted long enough to act on. */
  bool lasted(Rest rest, uint32_t now_ms, bool had_visit) {
    if (rest != rest_ || !running_) {
      rest_ = rest;
      since_ms_ = now_ms;
      running_ = true;
    }
    if (rest == Rest::BUSY) return false;
    const uint32_t need = rest == Rest::AWAY                   ? AWAY_MS
                          : rest == Rest::SILENT && had_visit  ? SILENT_VISIT_MS
                                                               : HOLD_MS;
    return now_ms - since_ms_ >= need;
  }

 private:
  Rest rest_ = Rest::BUSY;
  uint32_t since_ms_ = 0;
  bool running_ = false;
};

// ---------------------------------------------------------------- the first event of a wake

/**
 * The level the box stood at before the change that woke this up, for the box
 * tracker: the tare, unless the box was off the scale. The tare is then held for
 * its return, and a tracker that doesn't know it was away takes an empty box
 * for a big scoop, not for a deep clean. `slept_g`: NAN = unknown. `box_g`:
 * Empty Box Weight, 0 = not set.
 */
inline float prime_level(float tare_g, float slept_g, float box_g) {
  const float box_from_g = box_g > 0.0f ? 0.5f * box_g : 100.0f;  // BoxMonitor::below_box()
  return slept_g < box_from_g ? slept_g : tare_g;  // the tare for NAN
}

/** Shows the tracker (state_analyzer.h's BoxMonitor) a moment of that level. */
template<class Monitor> void prime_box(Monitor &m, float tare_g, float slept_g) {
  const float level_g = prime_level(tare_g, slept_g, m.config().box_g);
  // 3 s make it a level. For a scale without the box 1.2 s are enough to say so,
  // and too few to correct the zero by: that takes 3 s of real readings.
  const int n = level_g == tare_g ? 30 : 12;
  for (int i = 0; i < n; i++) m.process(level_g, level_g);
}

/**
 * An event opened for a change nobody saw. With nothing moving any more, only
 * the inactivity timeout closes it, after 2 min. That is long enough for a
 * scoop, which a brief bump that leaves the box some grams lower is not.
 */
class MissedEvent {
 public:
  /** `woke_on_change`: by one over the Wake Threshold, as opposed to a smaller one that lasted. */
  void open(bool woke_on_change) {
    bump_ = woke_on_change;
    moved_ = false;
  }
  /** Call every second or so. */
  void tick(bool active) { moved_ |= active; }
  /**
   * How long the box tracker should take the event for: 0 if what woke the box
   * was gone by itself. `left_g`: the level now, from the tare. Call once, at its end.
   */
  int box_duration(int duration_s, float left_g, float wake_g) {
    const bool gone = bump_ && !moved_ && fabsf(left_g) < wake_g;  // false for NAN
    bump_ = false;
    return gone ? 0 : duration_s;
  }

 private:
  bool bump_ = false;
  bool moved_ = false;
};
inline MissedEvent &missed_event() {
  static MissedEvent e;
  return e;
}

/**
 * A cat is on the scale, but no event began: ESPHome doesn't report a sensor's
 * first state as a change, so one that comes in the first seconds of a check-in
 * starts none. `had_event`: one is open, or was on this wake (activity ends some
 * seconds after its event). In maintenance somebody is at work on the box.
 */
inline bool event_missing(Mode mode, bool answers, bool active, bool had_event, float off_g, float wake_g) {
  return (mode == Mode::HEARTBEAT || mode == Mode::VISIT) && answers && active && !had_event && off_g >= wake_g;
}

// ---------------------------------------------------------------- how much litter is in it

/**
 * Litter in the box by its weight, in kg: what stands there less the empty box
 * and the waste in it. NAN if any of them is unknown, or for less than nothing.
 */
inline float litter_by_weight(float level_kg, float box_g, float waste_g) {
  if (!(box_g > 0.0f)) return NAN;
  const float kg = level_kg - box_g / 1000.0f - waste_g / 1000.0f;
  return kg > -0.1f ? std::max(kg, 0.0f) : NAN;
}

/**
 * The litter weight is worked out at a scoop or a top-up. Something that stood
 * on the box and was taken for litter would leave it wrong until the next one.
 * NAN = leave it: it is about right, or was unknown, as after a power cut. The
 * level drifts by tens of grams, so not for less.
 */
inline float corrected_litter(float shown_kg, float by_weight_kg) {
  static const float WRONG_KG = 0.1f;
  return fabsf(shown_kg - by_weight_kg) > WRONG_KG ? by_weight_kg : NAN;  // false for NAN
}

// ---------------------------------------------------------------- the last look before sleeping

/** Between deciding to sleep and sleeping, the last messages go out. What has happened meanwhile? */
struct LastLook {
  bool forced;           // the battery guard: sleep whatever is on the scale
  bool visit_was_open;   // when it was decided
  bool visit_open;       // now
  bool answers;          // there is a usable reading now
  float from_g, now_g;   // absolute level, then and now
};

enum class StayUp : uint8_t { NO, VISIT, MOVED };

inline StayUp last_look(const LastLook &l, float near_g) {
  if (l.forced) return StayUp::NO;
  if (l.visit_open && !l.visit_was_open) return StayUp::VISIT;
  if (l.answers && fabsf(l.now_g - l.from_g) >= near_g) return StayUp::MOVED;  // false for NAN
  return StayUp::NO;
}

// ---------------------------------------------------------------- why is it awake?

/** Debug mode turns itself off after this long, restarts included, or on a low battery. */
static const int DEBUG_MAX_MIN = 12 * 60;
static const float DEBUG_MIN_V = 3.5f;
static const float NO_BATTERY_V = 2.5f;  // below what a protected cell can show: the gauge has none

/** `minutes`: how long it has been on. `battery_v`: NAN = unknown (on USB, or no gauge). */
inline bool debug_over(int minutes, float battery_v) {
  return minutes >= DEBUG_MAX_MIN || (battery_v > NO_BATTERY_V && battery_v < DEBUG_MIN_V);
}

/** What the sleep rules know, for the Sleep Status line. It decides nothing. */
struct SleepFacts {
  bool debug;
  const char *would_sleep;  // the reason it may sleep now; null = it may not
  Mode mode;
  bool uploading, calibrated, held, cal_page;
  int maint_left_min;       // of Maintenance Time; 0 = over
  Rest rest;
  bool rest_long;           // at rest for long enough
  bool visit_open, active;
  float off_g;
  uint8_t missing_mask;
  bool wifi, broker;
  int visits_waiting;
  bool network_done;        // all sent, or given up on
};

/** One line: why it is awake, the first thing in the way of sleep first. */
inline void sleep_status(char *buf, size_t len, const SleepFacts &f) {
  const char *pre = f.debug ? "Debug on. Without it, awake: " : "Awake: ";
  if (f.uploading) snprintf(buf, len, "%sfirmware is being uploaded", pre);
  else if (!may_sleep()) snprintf(buf, len, "%snew firmware on trial", pre);
  else if (f.mode == Mode::WARMUP_TRACE) snprintf(buf, len, "%swarm-up trace running", pre);
  else if (f.would_sleep != nullptr)
    snprintf(buf, len, f.debug ? "Debug on. Would sleep now (%s)" : "Going to sleep (%s)", f.would_sleep);
  else if (!f.calibrated) snprintf(buf, len, "%sscale not calibrated", pre);
  else if (f.held) snprintf(buf, len, "%sheld by cmd/maintenance", pre);
  else if (f.mode == Mode::MAINTENANCE && f.cal_page) snprintf(buf, len, "%scalibration page open", pre);
  else if (f.mode == Mode::MAINTENANCE && f.maint_left_min > 0)
    snprintf(buf, len, "%smaintenance, %d min left", pre, f.maint_left_min);
  else if (f.rest == Rest::SILENT && !f.rest_long)
    snprintf(buf, len, "%sno usable reading (cells 0x%X)", pre, (unsigned) f.missing_mask);
  else if (f.visit_open) snprintf(buf, len, "%svisit open", pre);
  else if (f.active) snprintf(buf, len, "%smovement on the scale", pre);
  else if (f.rest == Rest::AWAY && !f.rest_long) snprintf(buf, len, "%sbox off the scale", pre);
  // To 10 g, or the line would change with the noise.
  else if (f.rest == Rest::MOVED) snprintf(buf, len, "%sscale %+.0f g off empty", pre, roundf(f.off_g / 10.0f) * 10.0f);
  else if (!f.rest_long) snprintf(buf, len, "%sscale settling", pre);
  else if (!f.network_done && !f.wifi) snprintf(buf, len, "%sno Wi-Fi, %d visits to send", pre, f.visits_waiting);
  else if (!f.network_done && !f.broker) snprintf(buf, len, "%sno broker, %d visits to send", pre, f.visits_waiting);
  else if (!f.network_done) snprintf(buf, len, "%ssending, %d visits waiting", pre, f.visits_waiting);
  else snprintf(buf, len, "%snothing in the way", pre);
}

// ---------------------------------------------------------------- MQTT stats

/** The configured check-in interval: the Heartbeat Interval setting, or its default until that is sane. */
inline uint32_t heartbeat_s(float minutes, uint32_t default_min) {
  return minutes >= 5.0f ? static_cast<uint32_t>(minutes * 60.0f) : default_min * 60;
}

/** Awake for long: is it time to check in again? Times are millis(), which may have wrapped in between. */
inline bool check_in_due(uint32_t now_ms, uint32_t last_ms, uint32_t interval_s) {
  return now_ms - last_ms >= interval_s * 1000;
}

/** What a check-in says beyond the wake figures. */
struct CheckIn {
  uint32_t at;           // Unix seconds; 0 = clock not set
  uint32_t heartbeat_s;  // check-in interval
  int pending;           // visits the broker hasn't confirmed
  // The running build (build_info()).
  const char *project;
  uint32_t chip;
  uint32_t slot;  // app slot size, bytes
  const char *fw;
  // Firmware updates: null until there is something to say.
  const char *ota_send = nullptr;
  const char *ota_result = nullptr;
  const char *ota_reason = nullptr;
  // The running totals, as Pet Assistant shows them for the mains box: NAN = unknown.
  float waste_g = NAN;
  float litter_kg = NAN;
  float litter_full_kg = NAN;   // Full Litter Weight; 0 = not set
  float visits = NAN;           // since the last clean
  uint32_t deep_clean_due = 0;  // Unix seconds; 0 = no deep clean seen yet
  float deep_clean_days = NAN;  // Litter Change Interval
  // The cats by name, and what the box takes them to weigh; 0 = not set.
  const char *cat_name[2] = {nullptr, nullptr};
  float cat_kg[2] = {NAN, NAN};
  float scale_kg = NAN;             // all that stands on the scale
  float box_g = NAN, lid_g = NAN;  // Empty Box Weight, 0 = not set; Lid Weight, 0 = no lid
  // The last orders from the app and what came of them (battery_remote.h).
  const char *set_id = nullptr;
  const char *set_result = nullptr;
  const char *clean_id = nullptr;
  const char *clean_result = nullptr;
  float chip_temp_c = NAN;  // ESP32-S3 internal temperature sensor; NAN = unknown
  float measured_box_g = NAN;     // empty box weighed at the last deep clean; NAN = none yet
  bool auto_box_weight = false;   // deep cleans update Empty Box Weight automatically
  bool auto_full_litter = false;  // refills past full raise Full Litter Weight automatically
};

/** This build's id: the first 8 hex characters of its ELF's SHA-256. */
inline const char *running_build() {
  static char fw[9];
  const uint8_t *h = esp_app_get_description()->app_elf_sha256;
  snprintf(fw, sizeof(fw), "%02x%02x%02x%02x", h[0], h[1], h[2], h[3]);
  return fw;
}

inline void build_info(CheckIn &c) {
  const esp_app_desc_t *app = esp_app_get_description();
  c.fw = running_build();
  c.project = app->project_name;
  c.chip = CONFIG_IDF_FIRMWARE_CHIP_ID;
  c.slot = esp_ota_get_running_partition()->size;
}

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

/** For our own identifiers only: nothing is escaped. */
inline void jstr(char *&p, char *end, const char *key, const char *v) {
  if (v != nullptr)
    jput(p, end, "\"%s\":\"%s\",", key, v);
  else
    jput(p, end, "\"%s\":null,", key);
}

// ---------------------------------------------------------------- the status page

/**
 * Whether the battery is charging, going by the gauge's own estimate in %/h. It
 * takes minutes to follow, and near zero is full, idle or a weak charger that
 * only covers what the awake box uses: that is "unsure", not "no".
 */
inline const char *charging_str(float rate, float battery_v) {
  if (!std::isfinite(rate) || !(battery_v > NO_BATTERY_V)) return "unknown";
  return rate >= 0.5f ? "yes" : rate <= -0.5f ? "no" : "unsure";
}

/** What /status shows (components/cal_page/status.html). */
struct StatusFacts {
  float kg;  // on the scale, from the tare
  float battery_pct, battery_v, rate;
  int battery_age_s;  // since the gauge was read; negative = not yet
  int left_min;       // of Maintenance Time, when that is what keeps it awake; else 0
  int pending;        // visits to send
  const char *sleep;  // sleep_status()
  SleepFacts why;
};

/** One line on the scale itself. */
inline void scale_line(char *buf, size_t len, const SleepFacts &f) {
  if (!f.calibrated) snprintf(buf, len, "Not calibrated yet");
  else if (f.rest == Rest::SILENT) {
    char *p = buf, *end = buf + len;
    jput(p, end, "No usable reading");
    if (f.missing_mask) jput(p, end, ": check cell");
    for (int c = 0; c < 4; c++)
      if (f.missing_mask >> c & 1) jput(p, end, " %d", c + 1);
  } else if (f.visit_open) snprintf(buf, len, "Visit in progress");
  else if (f.active) snprintf(buf, len, "Something is moving");
  else if (f.rest == Rest::EMPTY) snprintf(buf, len, "Empty, steady");
  else if (f.rest == Rest::MOVED) snprintf(buf, len, "Not at its empty weight");
  else if (f.rest == Rest::AWAY || f.rest == Rest::KNOWN) snprintf(buf, len, "Box is off the scale");
  else snprintf(buf, len, "Settling");
}

static const size_t STATUS_LEN = 512;

inline void status_json(char *buf, size_t len, const StatusFacts &f) {
  char scale[64];
  scale_line(scale, sizeof(scale), f.why);
  char *p = buf, *end = buf + len - 1;  // room for the closing brace
  jput(p, end, "{");
  jnum(p, end, "kg", f.why.calibrated && f.why.rest != Rest::SILENT ? f.kg : NAN, 3);
  jstr(p, end, "scale", scale);
  bool battery = f.battery_v > NO_BATTERY_V;
  jnum(p, end, "pct", battery ? f.battery_pct : NAN, 0);
  jnum(p, end, "v", battery ? f.battery_v : NAN, 2);
  jnum(p, end, "rate", battery ? f.rate : NAN, 1);
  jstr(p, end, "charging", charging_str(f.rate, f.battery_v));
  jnum(p, end, "age", f.battery_age_s >= 0 ? f.battery_age_s : NAN, 0);
  jstr(p, end, "sleep", f.sleep);
  jnum(p, end, "left", f.left_min, 0);
  jnum(p, end, "pending", f.pending, 0);
  jput(p, end, "\"wifi\":%s}", f.why.wifi ? "true" : "false");
}

/**
 * What stands on the scale now, for ${mqtt_topic}/live while the app keeps the
 * box awake. `litter_kg`: NAN unless the box is at rest with its lid on.
 */
inline void live_json(char *buf, size_t len, float kg, float litter_kg) {
  char *p = buf, *end = buf + len - 1;
  jput(p, end, "{");
  jnum(p, end, "kg", kg, 3);
  jnum(p, end, "litter_kg", litter_kg, 3);
  p[-1] = '}';
}

/** Holds stats_json() with every field at its longest, including ULP fields (host test). */
static const size_t STATS_LEN = 2560;

/** The check-in as JSON, for ${mqtt_topic}/stats (retained). */
inline void stats_json(char *buf, size_t len, float batt_v, float batt_pct, float batt_rate, float rssi,
                       const CheckIn &c) {
  State &s = state();
  Boot &b = boot();
  const Stats &st = s.st;
  uint32_t idle = st.slept;
  char *p = buf, *end = buf + len - 1;  // room for the closing brace
  jput(p, end, "{");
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
  jstr(p, end, "mode", mode_str(b.mode));
  jnum(p, end, "wake_cause", b.cause, 0);
  jnum(p, end, "boot_ms", b.wake_us / 1000.0, 1);
  jnum(p, end, "wake_reading_g", b.wake_reading_g, 1);
  jnum(p, end, "base_g", s.base_g, 1);
  jnum(p, end, "warm_g", s.warm_g, 1);
  jnum(p, end, "cold_offset_g", s.cold_off_g, 1);
  jnum(p, end, "checks", st.checks, 0);
  jnum(p, end, "visit_wakes", st.visit_wakes, 0);
  jnum(p, end, "false_wakes", st.false_wakes, 0);
  jnum(p, end, "timeouts", st.timeouts, 0);
  jnum(p, end, "missing_cells_mask", s.missing_mask, 0);
  jnum(p, end, "late_reads", st.late_reads, 0);
  jnum(p, end, "heartbeats", st.heartbeats, 0);
  jnum(p, end, "check_awake_avg_ms", idle ? st.sum_awake_us / 1000.0 / idle : NAN, 2);
  jnum(p, end, "check_awake_max_ms", idle ? st.max_awake_us / 1000.0 : NAN, 2);
  jnum(p, end, "check_awake_min_ms", idle ? st.min_awake_us / 1000.0 : NAN, 2);
  jnum(p, end, "boot_avg_ms", timed_wakes(s) ? st.sum_wake_us / 1000.0 / timed_wakes(s) : NAN, 2);
  jnum(p, end, "settle_avg_ms", st.checks ? st.sum_ready_us / 1000.0 / st.checks : NAN, 2);
  jnum(p, end, "full_wakes", st.full_wakes, 0);
  jnum(p, end, "full_awake_s", st.full_awake_ms / 1000.0, 0);
  jnum(p, end, "interval_s", s.set.interval_ms / 1000.0, 1);
  jnum(p, end, "wake_threshold_g", s.set.wake_g, 0);
  jnum(p, end, "battery_v", batt_v, 3);
  jnum(p, end, "battery_pct", batt_pct, 2);
  jnum(p, end, "battery_rate", batt_rate, 1);  // %/h, below zero is draining
  jnum(p, end, "chip_temp_c", c.chip_temp_c, 1);
  jnum(p, end, "rssi", rssi, 0);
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
  jnum(p, end, "measured_box_g", c.measured_box_g, 0);
  jbool(p, end, "auto_box_weight", c.auto_box_weight);
  jbool(p, end, "auto_full_litter", c.auto_full_litter);
  jnum(p, end, "scale_kg", c.scale_kg, 3);
  jstr(p, end, "set_id", c.set_id);
  jstr(p, end, "set_result", c.set_result);
  jstr(p, end, "clean_id", c.clean_id);
  jstr(p, end, "clean_result", c.clean_result);
#if BATTERY_ULP
  jstr(p, end, "checker", s.ulp.failed >= ulp::GIVE_UP_AFTER ? "main" : "ulp");
  jnum(p, end, "ulp_traps", s.ulp.traps, 0);
  jnum(p, end, "ulp_silent", s.ulp.silent, 0);
  jnum(p, end, "ulp_wrong", s.ulp.wrong, 0);
#endif
  if (p > buf && p[-1] == ',') p--;
  *p++ = '}';
  *p = '\0';
}

// ---------------------------------------------------------------- broker echo
//
// Proof that the broker has what we published: publish a random token to a
// topic we subscribe to ourselves, and wait to hear it back. The broker takes
// one connection's messages in order, so the echo proves everything published
// before it on that connection arrived. A QoS 1 publish "succeeding" only says
// the client took the bytes.

/** Which MQTT connection is up. Written by the main loop, read from any task. */
class MqttLink {
 public:
  /** Connected, and this connection's subscriptions have been sent. */
  void up() {
    if (++count_ == 0) count_ = 1;
    id_.store(count_);
  }
  void down() { id_.store(0); }
  /** 0 while down, else a number no earlier connection had. */
  uint32_t id() const { return id_.load(); }

 private:
  std::atomic<uint32_t> id_{0};
  uint32_t count_ = 0;
};

/**
 * One wait for one echo; never blocks. Waiters that may overlap need an
 * instance each. All of them are fed every message on the echo topic, and each
 * takes only its own token.
 */
class Echo {
 public:
  enum class Result : uint8_t { WAITING, HEARD, FAILED };
  static const size_t TOKEN_LEN = 8;

  /**
   * Start waiting, and write the token to publish. `link` is the connection
   * that carried what the echo is to confirm (MqttLink::id()). heard() knows the
   * token once this returns, so publish it only then.
   */
  void begin(uint32_t link, uint32_t random, uint32_t now_ms, uint32_t timeout_ms, char (&token)[TOKEN_LEN + 1]) {
    link_ = link;
    start_ms_ = now_ms;
    timeout_ms_ = timeout_ms;
    const uint32_t want = random | 1;  // never 0, which means heard
    snprintf(token, sizeof(token), "%08x", static_cast<unsigned>(want));
    want_.store(want);  // also ends the last wait: its token no longer matches
  }

  /** A message on the echo topic; from any task. */
  void heard(const char *data, size_t len) {
    if (len != TOKEN_LEN) return;
    char text[TOKEN_LEN + 1];
    memcpy(text, data, TOKEN_LEN);
    text[TOKEN_LEN] = '\0';
    // In one step, so that a begin() on another task can't be marked as heard.
    uint32_t token = static_cast<uint32_t>(strtoul(text, nullptr, 16));
    want_.compare_exchange_strong(token, 0);
  }

  /** Where the wait stands. `link_now` is MqttLink::id() now. */
  Result poll(uint32_t link_now, uint32_t now_ms) const {
    if (link_ == 0 || link_now != link_) return Result::FAILED;
    if (want_.load() == 0) return Result::HEARD;
    return now_ms - start_ms_ >= timeout_ms_ ? Result::FAILED : Result::WAITING;
  }

 private:
  std::atomic<uint32_t> want_{0};  // the token; 0 once heard. The only field another task touches
  uint32_t link_ = 0;
  uint32_t start_ms_ = 0;
  uint32_t timeout_ms_ = 0;
};

inline MqttLink &mqtt_link() {
  static MqttLink l;
  return l;
}

inline Echo &echo() {
  static Echo e;
  return e;
}

/** Publishes a token to the echo topic; set by the YAML, which has the client. */
using EchoSend = std::function<bool(const char *token)>;
inline EchoSend &echo_sender() {
  static EchoSend f;
  return f;
}

static const uint32_t ECHO_POLL_MS = 10;

/**
 * true once the broker is known to have everything published on connection
 * `link` before this call (take mqtt_link().id() before publishing it). Blocks
 * the calling task for up to `timeout_ms`; never call it from the main loop,
 * which is what delivers the echo.
 */
inline bool broker_confirms(uint32_t timeout_ms, uint32_t link = mqtt_link().id()) {
  if (link == 0 || link != mqtt_link().id() || !echo_sender()) return false;
  auto now_ms = [] { return static_cast<uint32_t>(esp_timer_get_time() / 1000); };
  char token[Echo::TOKEN_LEN + 1];
  echo().begin(link, esp_random(), now_ms(), timeout_ms, token);
  if (!echo_sender()(token)) return false;
  Echo::Result r;
  while ((r = echo().poll(mqtt_link().id(), now_ms())) == Echo::Result::WAITING) vTaskDelay(pdMS_TO_TICKS(ECHO_POLL_MS));
  if (r != Echo::Result::HEARD) ESP_LOGI(TAG, "No echo from the broker");
  return r == Echo::Result::HEARD;
}

// ---------------------------------------------------------------- warm-up trace (bench)

static const int TRACE_MAX_S = 300;

struct Trace {
  float sum[TRACE_MAX_S];
  uint16_t n[TRACE_MAX_S];
  int last = -1;
  bool done = false;
  char report[256];
};

inline Trace &trace() {
  static Trace t;
  return t;
}

/**
 * One 10 SPS reading (absolute g, uncorrected) after a stretch of idle checks.
 * Logs a 1 s mean per second since the HX711 powered up; after `dur_s`,
 * reports each point against the mean of the last 30 s. true once, when done.
 */
inline bool trace_sample(float g, int dur_s) {
  Trace &t = trace();
  Boot &b = boot();
  if (t.done || std::isnan(g)) return false;
  if (dur_s > TRACE_MAX_S) dur_s = TRACE_MAX_S;
  if (dur_s < 40) dur_s = 40;
  float ts = (esp_timer_get_time() - b.powerup_us) / 1e6f;
  int i = static_cast<int>(ts);
  if (i >= TRACE_MAX_S) i = TRACE_MAX_S - 1;
  if (i != t.last) {
    if (t.last >= 0 && t.n[t.last]) ESP_LOGI(TAG, "warmup %3d s: %8.1f g", t.last, t.sum[t.last] / t.n[t.last]);
    t.last = i;
  }
  t.sum[i] += g;
  t.n[i]++;
  if (ts < dur_s) return false;
  float ref = 0.0f;
  int rn = 0;
  for (int k = dur_s - 30; k < dur_s; k++)
    if (t.n[k]) {
      ref += t.sum[k] / t.n[k];
      rn++;
    }
  if (rn == 0) return false;
  ref /= rn;
  auto at = [&](int k) { return t.n[k] ? t.sum[k] / t.n[k] - ref : NAN; };
  State &s = state();
  snprintf(t.report, sizeof(t.report),
           "vs last 30 s (%.1f g): check %+.1f, 0 s %+.1f, 1 s %+.1f, 5 s %+.1f, 10 s %+.1f, 20 s %+.1f, 45 s %+.1f, "
           "60 s %+.1f, 90 s %+.1f g; learned cold offset %.1f g",
           ref, s.last_check_g - ref, at(0), at(1), at(5), at(10), at(20), at(45), at(60), at(90), s.cold_off_g);
  ESP_LOGI(TAG, "Warm-up trace: %s", t.report);
  t.done = true;
  return true;
}

/**
 * Only readings end the trace, and a cell that stops answering stops those.
 * true once, when it is long overdue; the reason is in trace().report.
 */
inline bool trace_gave_up(int dur_s) {
  static const int SLACK_S = 30;
  Trace &t = trace();
  Boot &b = boot();
  if (b.mode != Mode::WARMUP_TRACE || t.done) return false;
  if ((esp_timer_get_time() - b.powerup_us) / 1000000 < dur_s + SLACK_S) return false;
  t.done = true;
  snprintf(t.report, sizeof(t.report), "Gave up: no usable readings for the last part. Check the cells");
  ESP_LOGI(TAG, "Warm-up trace: %s", t.report);
  return true;
}

}  // namespace battery

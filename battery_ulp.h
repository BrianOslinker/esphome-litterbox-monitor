#pragma once
// The battery box with the idle check on the ULP-RISC-V: the main CPU's side. Included by
// battery_power.h, and only in a build with the ULP (litterbox-battery-ulp.yaml).
//
// Every sleep loads the program afresh, hands it the pins, the calibration and
// what the checks know so far, and starts it. It wakes the main CPU for a
// confirmed change, a small one that lasts, and a new scale fault. The main CPU's own timer wakes it
// for the heartbeat and the end of the warm-up trace's wait; then, and whenever
// anything is not as expected, it makes one check itself, the same way as
// without the ULP. If the ULP keeps failing, it goes on like that.
//
// A ULP that runs may still misread the scale. So the main CPU never takes its
// word: it takes a reading of its own after every wake by the ULP
// (second_look()), and compares readings at every check of its own (compare()).
// Only agreement clears the count of failures, never the ULP's say alone.
//
// Every start of the main CPU stops the program first, whatever the reason
// (stop(), also called by battery_ota before it can go back to another firmware).

#include <ulp_common.h>
#include <ulp_riscv.h>
#include <soc/rtc_io_reg.h>

#include "battery_ulp_logic.h"

// The program, embedded by ESPHome's esp32_ulp, and its variables. (ulp_main.h
// declares those too, as plain integers.)
extern const uint8_t BATTERY_ULP_BIN[] asm("_binary_ulp_main_bin_start");
extern const size_t BATTERY_ULP_BIN_LEN asm("ulp_main_bin_length");
extern battery_ulp_shared_t g_battery_ulp asm("ulp_battery_ulp");
extern uint32_t g_battery_ulp_sck asm("ulp_battery_ulp_sck");

namespace battery::ulp {

static_assert(STEP_CHECKS == BATTERY_ULP_STEP_CHECKS && LEARN_N == BATTERY_ULP_LEARN_N && FAULTS_SLOW == BATTERY_ULP_FAULTS_SLOW && quadhx::CH == BATTERY_ULP_CELLS);
static_assert(TRACK_ALPHA == 0.2f);  // battery_ulp_check() divides by 5
static_assert(int(OUT_IDLE) == BATTERY_ULP_IDLE && int(OUT_WAKE) == BATTERY_ULP_WAKE && int(OUT_FALSE) == BATTERY_ULP_FALSE &&
              int(OUT_TIMEOUT) == BATTERY_ULP_TIMEOUT && int(OUT_STEP) == BATTERY_ULP_STEP);

/** Failures without agreement in between, after which the main CPU makes the checks. */
static const uint8_t GIVE_UP_AFTER = 3;
/** A loose wire can make it look wrong, so it is tried again: after 1 day, then 2, 4, 8 and every 16. */
static const uint64_t RETRY_US = 24ULL * 3600 * 1000000;
static const uint8_t RETRY_DOUBLINGS = 4;
/** On probation the main CPU has to show now and then that it still wakes. */
static const uint32_t PROBATION_SLEEP_MS = 600000;

// ---------------------------------------------------------------- units

inline battery_ulp_q counts_to_q(double c) { return static_cast<battery_ulp_q>(llround(c * (1 << BATTERY_ULP_Q_BITS))); }
/** An absolute weight. */
inline battery_ulp_q g_to_q(const Settings &s, double g) { return counts_to_q(s.cal_tare + g / 1000.0 * s.cal_coef); }
/** A difference between two weights. */
inline battery_ulp_q diff_to_q(const Settings &s, double g) { return counts_to_q(g / 1000.0 * s.cal_coef); }
inline float q_to_g(const Settings &s, battery_ulp_q q) {
  return static_cast<float>((static_cast<double>(q) / (1 << BATTERY_ULP_Q_BITS) - s.cal_tare) / s.cal_coef * 1000.0);
}
inline float q_to_diff_g(const Settings &s, battery_ulp_q q) {
  return static_cast<float>(static_cast<double>(q) / (1 << BATTERY_ULP_Q_BITS) / s.cal_coef * 1000.0);
}
inline uint64_t us_to_ticks(uint64_t us) { return rtc_time_us_to_slowclk(us, esp_clk_slowclk_cal_get()); }

/** Can the check be done in the ULP's numbers? Any real calibration can. */
inline bool fits(const Settings &s) {
  if (!plausible_coef(s.cal_coef) || fabsf(s.cal_coef) > 1e8f) return false;  // 30 g in 32 bits
  if (!std::isfinite(s.cal_tare) || fabsf(s.cal_tare) > 1e10f || !std::isfinite(s.wake_g)) return false;
  for (float t : s.trim)
    if (!std::isfinite(t) || fabsf(t) > 100.0f) return false;
  return s.interval_ms >= 100 && s.interval_ms <= 60000;  // the ULP timer has 24 bits, about 120 s
}

// ---------------------------------------------------------------- before sleeping

inline void fill(battery_ulp_shared_t &sh, const State &s, const quadhx::Pins &hx, uint64_t now_tick) {
  const Settings &set = s.set;
  battery_ulp_cfg_t c = {};
  // The ULP's first run comes one interval from now, by a timer of its own.
  c.start_tick = now_tick + us_to_ticks(set.interval_ms * 750ULL);
  c.learn_tick = now_tick;
  if (s.since_warm_ms < LEARN_AFTER_MS) c.learn_tick += us_to_ticks((LEARN_AFTER_MS - s.since_warm_ms) * 1000ULL);
  const battery_ulp_q a = g_to_q(set, SCALE_MIN_KG * 1000.0), b = g_to_q(set, SCALE_MAX_KG * 1000.0);
  c.lo = a < b ? a : b;
  c.hi = a < b ? b : a;
  c.wake = battery_ulp_abs(diff_to_q(set, set.wake_g));
  c.track = battery_ulp_abs(diff_to_q(set, TRACK_G));
  c.has_warm = !std::isnan(s.warm_g);
  if (c.has_warm) c.warm = g_to_q(set, s.warm_g);
  c.has_first_ref = c.has_warm;
  if (c.has_first_ref)
    c.first_ref = g_to_q(set, static_cast<double>(s.warm_g) + (std::isnan(s.cold_off_g) ? 0.0 : s.cold_off_g));
  c.has_offset = !std::isnan(s.cold_off_g);
  c.step_checks = step_may_wake(s) ? STEP_CHECKS : 0;
  for (int i = 0; i < quadhx::CH; i++) {
    c.trim[i] = static_cast<int32_t>(lround(static_cast<double>(set.trim[i]) * (1 << BATTERY_ULP_TRIM_BITS)));
    c.dout[i] = static_cast<uint8_t>(hx.dout[i]);
  }
  c.ready_ticks = static_cast<uint32_t>(us_to_ticks(READY_TIMEOUT_US));
  // The ULP keeps its pace on a fault and leaves runs out instead.
  c.fault_skip = set.interval_ms < FAULT_INTERVAL_MS ? FAULT_INTERVAL_MS / set.interval_ms - 1 : 0;

  battery_ulp_live_t l = {};
  l.has_base = !std::isnan(s.base_g);
  if (l.has_base) l.base = g_to_q(set, s.base_g);
  l.learn_n = static_cast<uint8_t>(s.learn_n);
  l.learn_sum = diff_to_q(set, s.learn_sum);
  l.faults_in_row = s.faults_in_row;
  l.fault_told = s.fault_told;
  l.missing = s.missing_mask;
  l.step_n = s.set.cal_coef < 0 ? -s.step_n : s.step_n;  // in counts, heavier may be less
  l.min_check_ticks = UINT32_MAX;
  if (s.faults_in_row >= FAULTS_SLOW) l.skip = c.fault_skip;

  sh.cfg = c;
  sh.live[0] = l;
  sh.live[1] = l;
  sh.cur = 0;
  sh.runs = sh.awake_runs = 0;
  sh.layout = BATTERY_ULP_LAYOUT;
}

/**
 * How long the main CPU sleeps unless the ULP wakes it: until the next thing
 * that depends on time alone. Early is harmless, it then checks once and sleeps on.
 */
inline uint32_t main_sleep_ms(const State &s, bool on_probation) {
  const uint32_t hb = s.set.heartbeat_s * 1000u;
  uint32_t ms = UINT32_MAX;
  if (s.since_hb_ms < hb) ms = hb - s.since_hb_ms;
  if (s.trace_after_ms > s.since_warm_ms && s.trace_after_ms - s.since_warm_ms < ms)
    ms = s.trace_after_ms - s.since_warm_ms;
  if (ms == UINT32_MAX) return s.set.interval_ms;  // overdue
  if (on_probation && ms > PROBATION_SLEEP_MS) ms = PROBATION_SLEEP_MS;
  return ms > s.set.interval_ms ? ms : s.set.interval_ms;
}

/**
 * PD_SCK and the DOUTs from the main CPU's GPIO to the RTC GPIO the ULP uses.
 * PD_SCK is high and held, so nothing shows on the wire until the hold ends, and
 * then it is still high: the HX711s stay off.
 */
inline void give_pins(const quadhx::Pins &hx) {
  for (gpio_num_t p : hx.dout) {
    rtc_gpio_set_direction(p, RTC_GPIO_MODE_INPUT_ONLY);
    rtc_gpio_pullup_dis(p);
    rtc_gpio_pulldown_dis(p);
    rtc_gpio_init(p);
  }
  rtc_gpio_set_level(hx.sck, 1);
  rtc_gpio_set_direction(hx.sck, RTC_GPIO_MODE_OUTPUT_ONLY);
  rtc_gpio_init(hx.sck);
  gpio_hold_dis(hx.sck);
}

/** No program from before may run: not beside this one, nor while the main CPU has the pins. */
inline void stop() {
  ulp_riscv_timer_stop();
  ulp_riscv_halt();
  esp_rom_delay_us(20);  // as ulp_riscv_config_and_run(): a cycle of the slow clock
}

/**
 * Sleep with the ULP checking. Returns, with nothing changed, if the main CPU
 * has to go on checking itself. (It returns to enter_sleep(), which then does.)
 */
inline void sleep() {
  Boot &b = boot();
  State &s = state();
  if (s.ulp.failed >= GIVE_UP_AFTER && s.ulp.retry_us != 0 && esp_clk_rtc_time() >= s.ulp.retry_us) {
    s.ulp.failed = GIVE_UP_AFTER - 1;  // on trial: wrong once more and it is off again
    s.ulp.retry_us = 0;
    if (s.ulp.retries < UINT8_MAX) s.ulp.retries++;
  }
  if (s.ulp.failed >= GIVE_UP_AFTER || !fits(s.set)) return;
  stop();
  if (b.cause == ESP_SLEEP_WAKEUP_COCPU_TRAP_TRIG) {
    // It crashed: stopping isn't enough to be sure that it starts again. As
    // ESP-IDF's test "can be reloaded with a good firmware after a crash".
    ulp_riscv_reset();
    esp_rom_delay_us(20);
  }
  if (ulp_riscv_load_binary(BATTERY_ULP_BIN, BATTERY_ULP_BIN_LEN) != ESP_OK) return;
  if (ulp_set_wakeup_period(0, s.set.interval_ms * 1000u) != ESP_OK) return;
  gpio_set_level(b.sck, 1);
  gpio_hold_en(b.sck);
  if (b.rate != GPIO_NUM_NC) {  // at the check's rate all through the sleep: the ULP leaves it alone
    gpio_set_level(b.rate, s.set.sps80 ? 1 : 0);
    gpio_hold_en(b.rate);
  }
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);  // the ULP and its pins
  give_pins(b.hx);
  if (b.button != GPIO_NUM_NC) {
    rtc_gpio_pullup_en(b.button);
    rtc_gpio_pulldown_dis(b.button);
    esp_sleep_enable_ext1_wakeup_io(1ULL << b.button, ESP_EXT1_WAKEUP_ANY_LOW);
  }
  const uint32_t ms = main_sleep_ms(s, sleep_watchdog() != nullptr);
  esp_sleep_enable_timer_wakeup(static_cast<uint64_t>(ms) * 1000ULL);
  esp_sleep_enable_ulp_wakeup();
  const uint64_t now = rtc_time_get();
  s.slept_at_tick = now;
  s.sleep_target_tick = now + us_to_ticks(static_cast<uint64_t>(ms) * 1000ULL);
  s.ulp.asleep_us = esp_clk_rtc_time();
  s.ulp.armed = true;
  g_battery_ulp_sck = 1u << (b.sck + RTC_GPIO_OUT_DATA_W1TS_S);
  fill(g_battery_ulp, s, b.hx, now);
  if (sleep_watchdog() != nullptr) sleep_watchdog()(ms + ms / 4 + SLEEP_WATCHDOG_SLACK_MS);
  if (ulp_riscv_run() != ESP_OK) s.ulp.failed = GIVE_UP_AFTER;  // the timer still wakes us
  esp_deep_sleep_start();
}

// ---------------------------------------------------------------- after waking

/** What the ULP woke the main CPU for. */
enum class Woke : uint8_t { NOTHING, VISIT, FAULT, STEP };

/**
 * What the ULP has seen, into the state the main CPU's own check uses. `wake_us`
 * of this boot has to be known, except after a wake by the ULP: that gives it.
 */
inline Woke collect(uint64_t tick_now) {
  Boot &b = boot();
  State &s = state();
  const Settings &set = s.set;
  s.ulp.armed = false;
  const bool sane = g_battery_ulp.layout == BATTERY_ULP_LAYOUT;
  const battery_ulp_live_t l = g_battery_ulp.live[g_battery_ulp.cur & 1u];
  g_battery_ulp.layout = 0;
  const uint32_t asleep_ms = static_cast<uint32_t>((esp_clk_rtc_time() - s.ulp.asleep_us) / 1000);

  const bool trap = b.cause == ESP_SLEEP_WAKEUP_COCPU_TRAP_TRIG;
  const uint64_t first_due_ms = (s.faults_in_row >= FAULTS_SLOW ? FAULT_INTERVAL_MS : 0) + 3ULL * set.interval_ms + 2000;
  const bool silent = !sane || (l.checks == 0 && asleep_ms > first_due_ms);
  // It called at every run for at least three intervals, and something else woke
  // us. Cats are too rare to wait for three of these in a row: give up at once.
  const bool unheard = sane && l.wake != BATTERY_ULP_NO_WAKE && b.cause != ESP_SLEEP_WAKEUP_ULP &&
                       tick_now - l.wake_tick > us_to_ticks((3ULL * set.interval_ms + 2000) * 1000);
  if (trap) s.ulp.traps++;
  if (silent || unheard) s.ulp.silent++;
  if (unheard) s.ulp.failed = GIVE_UP_AFTER;
  else if (trap || silent) s.ulp.failed++;
  b.ulp_checked = sane && !trap && l.checks > 0;

  if (sane) {
    const uint32_t learned = s.learn_n;
    s.base_g = l.has_base ? q_to_g(set, l.base) : NAN;
    s.learn_n = l.learn_n;
    s.learn_sum = q_to_diff_g(set, l.learn_sum);
    if (learned < LEARN_N && s.learn_n >= LEARN_N) learned_offset(s);
    s.faults_in_row = l.faults_in_row;
    s.fault_told = l.fault_told;
    s.missing_mask = l.missing;
    s.step_n = s.set.cal_coef < 0 ? -l.step_n : l.step_n;
    if (l.checks > 0) s.last_check_g = l.has_last ? q_to_g(set, l.last) : NAN;
    if (l.false_wakes > 0 || l.wake == BATTERY_ULP_WAKE_VISIT)
      s.last_confirm_g = l.has_confirm ? q_to_g(set, l.last_confirm) : NAN;

    Stats &st = s.st;
    const uint32_t cal = esp_clk_slowclk_cal_get();
    st.checks += l.checks;
    st.timeouts += l.timeouts;
    st.late_reads += l.late_reads;
    st.false_wakes += l.false_wakes;
    st.slept += l.slept;
    st.sum_awake_us += rtc_time_slowclk_to_us(l.sum_check_ticks, cal);
    st.sum_ready_us += rtc_time_slowclk_to_us(l.sum_ready_ticks, cal);
    if (l.slept > 0) {
      const uint32_t lo = ticks_to_us(l.min_check_ticks), hi = ticks_to_us(l.max_check_ticks);
      if (lo < st.min_awake_us) st.min_awake_us = lo;
      if (hi > st.max_awake_us) st.max_awake_us = hi;
    }
    // Not the oldest: a check that was cut off may have begun to overwrite it.
    const uint32_t kept = l.checks < BATTERY_ULP_RING - 1 ? l.checks : BATTERY_ULP_RING - 1;
    for (uint32_t i = l.checks - kept; i != l.checks; i++) {
      const battery_ulp_timing_t &u = g_battery_ulp.ring[i % BATTERY_ULP_RING];
      Timing t = {};
      t.ready_us = ticks_to_us(u.ready_ticks);
      t.check_us = ticks_to_us(u.check_ticks);
      t.delta_g = q_to_diff_g(set, u.delta);
      t.outcome = static_cast<uint8_t>(u.outcome);
      push_timing(t);
    }
  }

  const Woke woke = !sane || trap                    ? Woke::NOTHING
                    : l.wake == BATTERY_ULP_WAKE_VISIT ? Woke::VISIT
                    : l.wake == BATTERY_ULP_WAKE_FAULT ? Woke::FAULT
                    : l.wake == BATTERY_ULP_WAKE_STEP  ? Woke::STEP
                                                 : Woke::NOTHING;
  if (woke != Woke::NOTHING) {
    b.wake_us = ticks_to_us(tick_now - l.wake_tick);
    b.powered_before_us = ticks_to_us(tick_now - l.power_tick);
    if (woke == Woke::VISIT) b.wake_reading_g = s.last_confirm_g;
    if (woke == Woke::STEP) b.wake_reading_g = s.last_check_g;
  }
  // The check that follows counts the time since the timer went off itself.
  const uint32_t boot_ms = b.wake_us / 1000;
  const uint32_t add = asleep_ms > boot_ms ? asleep_ms - boot_ms : 0;
  s.since_warm_ms += add;
  s.since_hb_ms += add;
  return woke;
}

/** The main CPU's own reading agreed with the ULP's, or not. Once given up, it stays so until the retry. */
inline void judge(bool agreed) {
  State &s = state();
  if (s.ulp.failed >= GIVE_UP_AFTER) return;
  if (agreed) {
    s.ulp.failed = 0;
  } else {
    s.ulp.failed++;
    s.ulp.wrong++;
    if (s.ulp.failed >= GIVE_UP_AFTER) {
      const uint8_t n = s.ulp.retries < RETRY_DOUBLINGS ? s.ulp.retries : RETRY_DOUBLINGS;
      s.ulp.retry_us = esp_clk_rtc_time() + (RETRY_US << n);
    }
  }
}

/**
 * After a wake by the ULP, with the HX711s still on: does the main CPU see it
 * too? If not, it goes on to a check of its own as if nobody had called. In
 * doubt the ULP is believed: a full wake too many beats a missed cat.
 */
inline bool second_look(Woke woke) {
  Boot &b = boot();
  State &s = state();
  const uint8_t missing = s.missing_mask;
  float c;
  float g = hx_read(&c, READY_TIMEOUT_US) ? counts_to_g(s.set, c) : NAN;
  if (!in_scale_range(g)) {  // false for NAN: no reading here either
    s.missing_mask = missing;
    return true;
  }
  if (woke == Woke::VISIT) {
    const float ref = idle_ref_g(s);
    if (std::isnan(ref)) return true;
    if (fabsf(g - ref) >= s.set.wake_g) {
      // The other way round (someone at work on the box) proves nothing about the ULP.
      if ((g > ref) == (b.wake_reading_g > ref)) judge(true);
      return true;
    }
    s.st.false_wakes++;
    b.wake_reading_g = NAN;
  } else if (woke == Woke::STEP) {
    const float ref = idle_ref_g(s), ulp_g = b.wake_reading_g;
    const bool agreed = fabsf(g - ulp_g) < s.set.wake_g;  // as compare(): so small a change may just have ended
    if (agreed || fabsf(g - ref) < s.set.wake_g) judge(agreed);  // else something has just stepped on
    if (agreed && fabsf(g - ref) >= TRACK_G && (g > ref) == (ulp_g > ref)) return true;
    // Too small a difference to blame the ULP for, so nothing else would stop
    // one that is off by this much from calling every few checks.
    s.step_wakes++;
    b.wake_reading_g = NAN;
    b.ulp_checked = false;  // counted
    return false;
  } else {
    // The fault is the ULP's, or already over. One of the scale's is still news.
    s.fault_told = false;
    s.faults_in_row = 0;
  }
  judge(false);
  b.ulp_checked = false;  // counted
  return false;
}

/** At a check by the main CPU: its reading, and the ULP's last one (NAN: it got none). */
inline void compare(float ulp_g, float g) {
  if (boot().ulp_checked) judge(fabsf(g - ulp_g) < state().set.wake_g);  // false for NAN
}

}  // namespace battery::ulp

#pragma once
// Battery box: the idle check in whole numbers, for the ULP-RISC-V (ulp/battery_ulp.c).
// The Mac tests compile the same file (tools/battery/host_test/ulp_test.cpp).
//
// It does what early_check() in battery_power.h does with floats on the main CPU:
// power the four HX711s up, discard one conversion, compare the next with the
// baseline, confirm a change with a third, follow drift, learn the cold offset.
// The ULP has no FPU, so weights are counts times 256 here (battery_ulp_q); the main
// CPU converts calibration, trims and limits before it sleeps, and the results
// back to grams when it wakes (battery_ulp.h).
//
// C, as the ULP program is C. The check itself is for includers that define
// BATTERY_ULP_WITH_CHECK and the battery_ulp_hal_* functions; others get the data only.

#include <stdbool.h>
#include <stdint.h>

/** Weight in counts (trimmed sum of the four cells) times 256. */
typedef int64_t battery_ulp_q;
#define BATTERY_ULP_Q_BITS 8
/** Trims are multiplied by 2^24: as fine as the float they come from. */
#define BATTERY_ULP_TRIM_BITS 24

#define BATTERY_ULP_CELLS 4
#define BATTERY_ULP_ALL 0xFu
/** As in battery_power.h, which checks that they are the same. */
#define BATTERY_ULP_LEARN_N 8
#define BATTERY_ULP_FAULTS_SLOW 3
#define BATTERY_ULP_STEP_CHECKS 6
#define BATTERY_ULP_RING 8
/** Runs in a row with the main CPU awake after which the program stops itself. */
#define BATTERY_ULP_ORPHAN_RUNS 3
/** Changes with the layout below. The main CPU writes it last. */
#define BATTERY_ULP_LAYOUT 0xB2110002u

enum { BATTERY_ULP_NO_WAKE = 0, BATTERY_ULP_WAKE_VISIT = 1, BATTERY_ULP_WAKE_FAULT = 2, BATTERY_ULP_WAKE_STEP = 3 };
/** The same numbers as battery::Outcome. */
enum { BATTERY_ULP_IDLE = 0, BATTERY_ULP_WAKE = 1, BATTERY_ULP_FALSE = 2, BATTERY_ULP_TIMEOUT = 3, BATTERY_ULP_STEP = 6 };

/** Written by the main CPU before it sleeps, only read here. */
typedef struct {
  uint64_t start_tick;  // no check before this RTC tick: the main CPU is still going to sleep
  uint64_t learn_tick;  // the cold offset is learned from checks from this tick on
  battery_ulp_q lo, hi;       // what the scale can sensibly read
  battery_ulp_q wake;         // wake threshold
  battery_ulp_q track;        // drift within this moves the baseline
  battery_ulp_q warm;         // warm level when the main CPU went to sleep
  battery_ulp_q first_ref;    // compared with while there is no baseline
  int32_t trim[BATTERY_ULP_CELLS];
  uint32_t ready_ticks;  // a reading may take this long
  uint32_t fault_skip;   // runs left out between checks of a scale that gives no reading
  uint8_t dout[BATTERY_ULP_CELLS];  // GPIO numbers
  uint8_t has_warm, has_first_ref;
  uint8_t has_offset;   // the cold offset is known, and in first_ref
  uint8_t step_checks;  // wake for a change smaller than `wake` after this many checks; 0 = don't
} battery_ulp_cfg_t;

/** One check, for the log. Ticks of the RTC slow clock. */
typedef struct {
  uint32_t ready_ticks, check_ticks;
  int32_t delta;  // reading minus reference, counts * 256, cut to 32 bits
  uint32_t outcome;
} battery_ulp_timing_t;

/** What the checks know and have counted since the main CPU went to sleep. */
typedef struct {
  battery_ulp_q base, learn_sum, last, last_confirm;
  uint64_t sum_check_ticks, sum_ready_ticks;
  uint64_t wake_tick;   // when it asked the main CPU to wake ...
  uint64_t power_tick;  // ... and when it had powered the HX711s up (they stay on then)
  uint32_t checks, timeouts, late_reads, false_wakes, slept;
  uint32_t min_check_ticks, max_check_ticks;
  uint32_t skip;  // runs still to leave out
  uint8_t has_base, has_last, has_confirm, learn_n;
  uint8_t faults_in_row, fault_told, missing, wake;
  int8_t step_n;  // checks in a row off by `track` or more, but less than `wake`; < 0 = fewer counts
  uint8_t pad[7];
} battery_ulp_live_t;

/**
 * The RTC memory both sides use. The main CPU may stop the ULP at any moment,
 * so a check works on the copy that isn't in use and switches over at the end:
 * `cur` always names a whole one, and a check that was cut off never happened.
 */
typedef struct {
  volatile uint32_t layout;
  volatile uint32_t cur;
  uint32_t awake_runs;
  uint32_t runs;
  battery_ulp_cfg_t cfg;
  battery_ulp_live_t live[2];
  battery_ulp_timing_t ring[BATTERY_ULP_RING];  // check n is at n % BATTERY_ULP_RING
} battery_ulp_shared_t;

// The two compilers have to agree on the layout.
#ifdef __cplusplus
#define BATTERY_ULP_ASSERT(c) static_assert(c, #c)
#else
#define BATTERY_ULP_ASSERT(c) _Static_assert(c, #c)
#endif
BATTERY_ULP_ASSERT(sizeof(battery_ulp_cfg_t) == 96);
BATTERY_ULP_ASSERT(sizeof(battery_ulp_live_t) == 112);
BATTERY_ULP_ASSERT(sizeof(battery_ulp_shared_t) == 16 + 96 + 2 * 112 + BATTERY_ULP_RING * 16);

static inline battery_ulp_q battery_ulp_abs(battery_ulp_q v) { return v < 0 ? -v : v; }

#ifdef BATTERY_ULP_WITH_CHECK
// ---------------------------------------------------------------- hardware, by the includer

/** RTC slow-clock ticks; counts through deep sleep. */
static uint64_t battery_ulp_hal_ticks(void);
/** Levels of the RTC GPIOs, bit n for GPIO n. */
static uint32_t battery_ulp_hal_inputs(void);
static void battery_ulp_hal_sck(int level);
/** Is the main CPU in deep sleep? */
static bool battery_ulp_hal_main_asleep(void);
static void battery_ulp_hal_wake_main(void);
/** Don't start this program again. */
static void battery_ulp_hal_timer_stop(void);

// ---------------------------------------------------------------- the check

/** Bit c for cell c whose DOUT is low. */
static inline uint32_t battery_ulp_low_cells(const battery_ulp_cfg_t *cfg, uint32_t inputs) {
  uint32_t m = 0;
  for (int c = 0; c < BATTERY_ULP_CELLS; c++)
    if (!((inputs >> cfg->dout[c]) & 1u)) m |= 1u << c;
  return m;
}

/**
 * All four out at once, 24 bits and the 25th pulse. PD_SCK is high for two
 * register reads; nothing can interrupt the ULP in between (its interrupts are
 * off), so it can't come near the 60 us that power the chips down. The bits are
 * sorted out afterwards, to keep the read short. Returns the cells whose DOUT
 * was low after it (battery_power.h: a late sample).
 */
static uint32_t battery_ulp_clock_out(const battery_ulp_cfg_t *cfg, int32_t raw[BATTERY_ULP_CELLS]) {
  uint32_t in[24];
  for (int bit = 0; bit < 24; bit++) {
    battery_ulp_hal_sck(1);
    (void) battery_ulp_hal_inputs();  // DOUT is valid 0.1 us after the edge
    in[bit] = battery_ulp_hal_inputs();
    battery_ulp_hal_sck(0);
    (void) battery_ulp_hal_inputs();  // low for 0.2 us at least
  }
  battery_ulp_hal_sck(1);
  (void) battery_ulp_hal_inputs();
  (void) battery_ulp_hal_inputs();
  battery_ulp_hal_sck(0);
  (void) battery_ulp_hal_inputs();
  (void) battery_ulp_hal_inputs();
  const uint32_t late = battery_ulp_low_cells(cfg, battery_ulp_hal_inputs());
  for (int c = 0; c < BATTERY_ULP_CELLS; c++) {
    uint32_t d = 0;
    for (int bit = 0; bit < 24; bit++) d = (d << 1) | ((in[bit] >> cfg->dout[c]) & 1u);
    if (d & 0x800000u) d |= 0xFF000000u;
    raw[c] = (int32_t) d;
  }
  return late;
}

/** hx_read() of battery_power.h: false after `ready_ticks`, with the cells to blame in `missing`. */
static bool battery_ulp_read(const battery_ulp_cfg_t *cfg, battery_ulp_live_t *l, battery_ulp_q *out) {
  const uint32_t t0 = (uint32_t) battery_ulp_hal_ticks();
  uint32_t stuck = 0;
  for (;;) {
    uint32_t ready;
    while ((ready = battery_ulp_low_cells(cfg, battery_ulp_hal_inputs())) != BATTERY_ULP_ALL) {
      if ((uint32_t) battery_ulp_hal_ticks() - t0 > cfg->ready_ticks) {
        l->missing = (uint8_t) (stuck ? stuck : (~ready & BATTERY_ULP_ALL));
        return false;
      }
    }
    int32_t raw[BATTERY_ULP_CELLS];
    const uint32_t late = battery_ulp_clock_out(cfg, raw);
    if (late == 0) {
      int64_t sum = 0;
      for (int c = 0; c < BATTERY_ULP_CELLS; c++) sum += (int64_t) raw[c] * cfg->trim[c];
      *out = sum >> (BATTERY_ULP_TRIM_BITS - BATTERY_ULP_Q_BITS);
      return true;
    }
    l->late_reads++;
    stuck = late;
    if ((uint32_t) battery_ulp_hal_ticks() - t0 > cfg->ready_ticks) {
      l->missing = (uint8_t) late;
      return false;
    }
  }
}

/** One check. Leaves the HX711s off, unless it wakes the main CPU (`l->wake`). */
static void battery_ulp_check(const battery_ulp_cfg_t *cfg, battery_ulp_live_t *l, battery_ulp_timing_t *t) {
  const uint64_t start = battery_ulp_hal_ticks();
  battery_ulp_hal_sck(0);
  l->power_tick = start;
  battery_ulp_q first, g = 0;
  bool ok = battery_ulp_read(cfg, l, &first);
  t->ready_ticks = (uint32_t) (battery_ulp_hal_ticks() - start);
  ok = ok && battery_ulp_read(cfg, l, &g);  // the first conversion is discarded
  if (ok && (g < cfg->lo || g > cfg->hi)) {
    ok = battery_ulp_read(cfg, l, &g);
    if (ok) {
      ok = g >= cfg->lo && g <= cfg->hi;
      if (!ok) l->missing = 0;
    }
  }
  if (ok) l->faults_in_row = 0;
  else if (l->faults_in_row < UINT8_MAX) l->faults_in_row++;
  l->has_last = ok;
  if (ok) l->last = g;
  l->checks++;
  l->sum_ready_ticks += t->ready_ticks;

  const bool has_ref = l->has_base || cfg->has_first_ref;
  const battery_ulp_q ref = l->has_base ? l->base : cfg->first_ref;
  const battery_ulp_q delta = ok && has_ref ? g - ref : 0;
  t->delta = delta > INT32_MAX ? INT32_MAX : delta < INT32_MIN ? INT32_MIN : (int32_t) delta;
  t->outcome = BATTERY_ULP_IDLE;

  if (!ok) {
    t->outcome = BATTERY_ULP_TIMEOUT;
    l->timeouts++;
    if (!l->fault_told) l->wake = BATTERY_ULP_WAKE_FAULT;
    l->fault_told = 1;
  } else if (!has_ref) {
    l->base = g;
    l->has_base = 1;
  } else if (battery_ulp_abs(delta) >= cfg->wake) {
    l->step_n = 0;
    battery_ulp_q g3 = 0;
    l->has_confirm = battery_ulp_read(cfg, l, &g3);
    l->last_confirm = g3;
    const battery_ulp_q d3 = g3 - ref;
    if (l->has_confirm && battery_ulp_abs(d3) >= cfg->wake && (d3 > 0) == (delta > 0)) {
      l->wake = BATTERY_ULP_WAKE_VISIT;
      t->outcome = BATTERY_ULP_WAKE;
    } else {
      t->outcome = BATTERY_ULP_FALSE;
      l->false_wakes++;
    }
  } else {
    const bool near = battery_ulp_abs(delta) < cfg->track;
    if (!l->has_base) {
      if (near || !cfg->has_offset) {
        l->base = g;
        l->has_base = 1;
      }
    } else if (near) {
      l->base += (int32_t) (g - l->base) / 5;  // TRACK_ALPHA; the main CPU makes sure this fits
    }
    const int side = delta > 0 ? 1 : -1;
    if (near) l->step_n = 0;
    else if (l->step_n * side <= 0) l->step_n = (int8_t) side;
    else if (l->step_n * side < BATTERY_ULP_STEP_CHECKS) l->step_n = (int8_t) (l->step_n + side);
    if (cfg->step_checks && l->step_n * side >= cfg->step_checks) {
      l->wake = BATTERY_ULP_WAKE_STEP;
      t->outcome = BATTERY_ULP_STEP;
    }
    if (cfg->has_warm && start >= cfg->learn_tick && l->learn_n < BATTERY_ULP_LEARN_N) {
      if (near) {
        l->learn_sum += g - cfg->warm;
        l->learn_n++;
      } else {
        l->learn_sum = 0;
        l->learn_n = 0;
      }
    }
  }

  if (l->wake == BATTERY_ULP_NO_WAKE) battery_ulp_hal_sck(1);
  const uint64_t end = battery_ulp_hal_ticks();
  t->check_ticks = (uint32_t) (end - start);
  if (l->wake != BATTERY_ULP_NO_WAKE) {
    l->wake_tick = end;
  } else if (ok) {
    l->slept++;
    l->sum_check_ticks += t->check_ticks;
    if (t->check_ticks > l->max_check_ticks) l->max_check_ticks = t->check_ticks;
    if (t->check_ticks < l->min_check_ticks) l->min_check_ticks = t->check_ticks;
  }
  if (l->faults_in_row >= BATTERY_ULP_FAULTS_SLOW) l->skip = cfg->fault_skip;
}

/** One start of the program by the ULP timer. */
static void battery_ulp_run(battery_ulp_shared_t *sh) {
  if (sh->layout != BATTERY_ULP_LAYOUT) {
    battery_ulp_hal_timer_stop();
    return;
  }
  sh->runs++;
  // The main CPU stops this program as soon as it is up. If it is up and hasn't,
  // it runs a firmware that doesn't know about us.
  if (!battery_ulp_hal_main_asleep()) {
    if (++sh->awake_runs >= BATTERY_ULP_ORPHAN_RUNS) battery_ulp_hal_timer_stop();
    return;
  }
  sh->awake_runs = 0;
  const uint32_t cur = sh->cur & 1u;
  if (sh->live[cur].wake != BATTERY_ULP_NO_WAKE) {  // it hasn't heard us
    battery_ulp_hal_wake_main();
    return;
  }
  if (battery_ulp_hal_ticks() < sh->cfg.start_tick) return;
  if (sh->live[cur].skip > 0) {
    sh->live[cur].skip--;
    return;
  }
  battery_ulp_live_t *next = &sh->live[cur ^ 1u];
  *next = sh->live[cur];
  battery_ulp_check(&sh->cfg, next, &sh->ring[next->checks % BATTERY_ULP_RING]);
  __asm__ volatile("" : : : "memory");
  sh->cur = cur ^ 1u;
  if (next->wake != BATTERY_ULP_NO_WAKE) battery_ulp_hal_wake_main();
}
#endif  // BATTERY_ULP_WITH_CHECK

// The compiled ULP program (ulp_main.elf) in ulp_emu.h, with the HX711s of
// hx711.h, beside the same C code compiled for the Mac. See README.md.
#define BATTERY_ULP_WITH_CHECK
#include "battery_ulp_logic.h"

#include <array>
#include <cmath>
#include <random>

#include "hx711.h"
#include "ulp_emu.h"

// ---------------------------------------------------------------- the world of one ULP

static const int SCK_PIN = 2;
static const uint32_t RDY = RTC_CNTL_RDY_FOR_WAKEUP, UP = RTC_CNTL_MAIN_STATE_IN_IDLE;
static const int64_t NEVER = INT64_MAX / 2, MS = 17500;

struct World : Bus {
  int64_t t = 0;        // ULP cycles
  uint64_t tick0 = 0;   // the RTC timer at t = 0
  Hx hx;
  // The main CPU: asleep and ready to be woken from ready_at to wakes_at, up from up_at.
  int64_t ready_at = 0, wakes_at = NEVER, up_at = NEVER;
  int64_t forced = -1;  // or this value of the status register, whatever it does
  std::vector<int64_t> wakes;
  int lost = 0, stopped = 0;
  std::vector<int64_t> *trace = nullptr;

  void spend(uint64_t c) override { t += c; if (trace) trace->push_back(t); }
  uint32_t inputs() override { return hx.inputs(t); }
  void outputs(uint32_t set, uint32_t clear) override {
    if ((set | clear) != 1u << SCK_PIN) throw Fault("drives a pin that isn't PD_SCK");
    hx.set_sck(t, set != 0);
  }
  // 136 kHz: ESP-IDF 6.1.1, ulp-risc-v.rst. 48 bits: RTC_CNTL_TIMER_VALUE0_HIGH.
  uint64_t ticks() override { return (tick0 + t * 34 / 4375) & 0xFFFFFFFFFFFF; }
  uint64_t cycles_until(uint64_t tick) override {
    const uint64_t now = ticks();
    return tick <= now ? 0 : (tick - now - 1) * 4375 / 34 + 1;
  }
  uint64_t quiet_cycles() override { return hx.quiet(t); }
  uint32_t low_power_state() override {
    if (forced >= 0) return (uint32_t) forced;
    return t >= up_at ? UP : t >= ready_at && t < wakes_at ? RDY : 0;
  }
  void wake_main() override {  // ulp_instruction_set.rst: no effect while RDY_FOR_WAKEUP is 0
    if (low_power_state() & RDY) wakes.push_back(t); else lost++;
  }
  void timer_off() override { stopped++; }
};

// ---------------------------------------------------------------- the C code on the Mac

static World *g_nat;
static uint64_t battery_ulp_hal_ticks(void) { g_nat->t += 40; return g_nat->ticks(); }
static uint32_t battery_ulp_hal_inputs(void) {
  g_nat->t += 8;
  const int64_t q = g_nat->hx.quiet(g_nat->t);
  if (q > 0) g_nat->t += std::min<int64_t>(q, 1000);
  return g_nat->hx.inputs(g_nat->t);
}
static void battery_ulp_hal_sck(int level) { g_nat->t += 10; g_nat->hx.set_sck(g_nat->t, level); }
static bool battery_ulp_hal_main_asleep(void) { const uint32_t s = g_nat->low_power_state(); return (s & RDY) || !(s & UP); }
static void battery_ulp_hal_wake_main(void) { if (g_nat->low_power_state() & RDY) g_nat->wakes.push_back(g_nat->t); }
static void battery_ulp_hal_timer_stop(void) { g_nat->stopped++; }

// ---------------------------------------------------------------- results

static int g_fails, g_scenario_fails;
static std::string g_elf;
#define CHECK(c, ...) do { if (!(c)) { g_fails++; if (g_scenario_fails++ < 3) { \
  printf("  FAIL line %d: %s: ", __LINE__, #c); printf(__VA_ARGS__); printf("\n"); } } } while (0)

struct Totals {
  int64_t max_high = 0, min_high = INT64_MAX, min_low = INT64_MAX, min_t1 = INT64_MAX, reads = 0, runs = 0;
  uint32_t low_sp = 4096;
  uint64_t instructions = 0;
  std::vector<uint8_t> ran;
} g_tot;

// ---------------------------------------------------------------- the program and its double

static const double COEF = 20000, TARE = 100000, TRIM[4] = {1.1013, 0.9027, 0.9989, 1.0041};
static double counts_of(double g) { return TARE + g / 1000 * COEF; }
static battery_ulp_q q_of(double counts) { return llround(counts * 256); }

static uint32_t hash32(uint32_t a, uint32_t b, uint32_t c) {
  uint64_t h = (a * 0x9E3779B97F4A7C15ull) ^ (b * 0xC2B2AE3D27D4EB4Full) ^ (c * 0x165667B19E3779F9ull);
  h ^= h >> 31; h *= 0xD6E8FEB86659FD93ull; h ^= h >> 32; h *= 0xD6E8FEB86659FD93ull;
  return (uint32_t) (h >> 32);
}

struct Rig {
  Emu emu{g_elf};
  World w, n;                 // the program's, and the native code's
  battery_ulp_shared_t nat{};
  int64_t period = 2000 * MS;
  double noise = 0.5;         // grams, +/-
  bool compare = true;
  std::function<double(int n, int k)> grams = [](int, int) { return 5000.0; };
  bool total = true;          // its pulse times count for the last lines
  int64_t run_cycles = 0;
  std::string torn;

  battery_ulp_shared_t &sh() { return *(battery_ulp_shared_t *) (emu.mem + emu.sym("battery_ulp")); }
  battery_ulp_live_t live() { return sh().live[sh().cur & 1]; }

  explicit Rig(bool sps80 = false, double warm = 5000, bool base = true) {
    emu.bus = &w;
    battery_ulp_cfg_t c{};
    c.lo = q_of(counts_of(-20000)), c.hi = q_of(counts_of(60000));
    c.wake = q_of(0.1 * COEF), c.track = q_of(0.03 * COEF);
    c.warm = c.first_ref = q_of(counts_of(warm));
    c.has_warm = c.has_first_ref = 1;
    for (int i = 0; i < 4; i++) c.trim[i] = (int32_t) lround(TRIM[i] * (1 << 24)), c.dout[i] = w.hx.pin[i];
    c.ready_ticks = 81600;  // 600 ms
    c.fault_skip = 29;
    emu.timeout_ticks = c.ready_ticks;
    battery_ulp_live_t l{};
    l.has_base = base;
    l.base = base ? q_of(counts_of(warm)) : 0;
    l.min_check_ticks = UINT32_MAX;
    nat.cfg = c, nat.live[0] = nat.live[1] = l, nat.layout = BATTERY_ULP_LAYOUT;
    memcpy(&sh(), &nat, sizeof nat);
    *(uint32_t *) (emu.mem + emu.sym("battery_ulp_sck")) = 1u << (SCK_PIN + RTC_GPIO_OUT_DATA_W1TS_S);
    for (World *x : {&w, &n}) {
      // Their own oscillators; and no conversion due just when the 600 ms are up.
      for (int i = 0; i < 4; i++) x->hx.chip[i].pace = 1.003 + 0.0004 * i;
      x->hx.sps80 = sps80;
      x->hx.sample = [this](int p, int k, int c) {
        const double g = grams(p, k) + noise * (hash32(p, k, c) / 2147483648.0 - 1);
        return (int32_t) std::clamp<double>(llround(counts_of(g) / 4 / TRIM[c]), -8388608, 8388607);
      };
    }
    w.t = n.t = 10000 * MS;
  }
  Rig(const Rig &) = delete;
  void both(const std::function<void(World &)> &f) { f(w); f(n); }
  void config(const std::function<void(battery_ulp_shared_t &)> &f) { f(sh()); f(nat); }

  /** What the main CPU would find if it stopped the program after this store. */
  void watch(const battery_ulp_shared_t &old, battery_ulp_live_t &done, bool &switched) {
    const battery_ulp_shared_t &s = sh();
    const battery_ulp_live_t l = s.live[s.cur & 1];
    if (!switched && s.cur != old.cur) { switched = true; done = l; }
    const battery_ulp_live_t &was = old.live[old.cur & 1];
    battery_ulp_live_t skipped = was;
    skipped.skip--;
    const bool ok = switched ? !memcmp(&l, &done, sizeof l) : !memcmp(&l, &was, sizeof l) || !memcmp(&l, &skipped, sizeof l);
    if (!ok || s.layout != old.layout || memcmp(&s.cfg, &old.cfg, sizeof s.cfg)) torn = "results half written, or settings changed";
  }

  /** One start of the program, and of its double; checks what always has to hold. */
  void run() {
    const battery_ulp_shared_t old = sh();
    const size_t wakes = w.wakes.size();
    const int64_t t0 = w.t;
    battery_ulp_live_t done{};
    bool switched = false;
    emu.on_store = [&](uint32_t) { watch(old, done, switched); };
    emu.run();
    emu.on_store = nullptr;
    run_cycles = w.t - t0;
    const battery_ulp_live_t l = live();
    CHECK(torn.empty(), "%s", torn.c_str());
    CHECK(w.hx.wrong.empty(), "%s", w.hx.wrong.c_str());
    CHECK(w.hx.pulses == 0 || (w.hx.pulses == 1 && w.hx.sck), "stopped after %d pulses", w.hx.pulses);
    // One wake for a reason, none without; the HX711s are left on only for that.
    const size_t asked = w.wakes.size() - wakes;
    if (l.wake && w.forced < 0 && w.ready_at <= t0 && w.wakes_at == NEVER) CHECK(asked == 1, "%zu wakes asked for", asked);
    if (!l.wake) CHECK(asked == 0 && w.lost == 0, "a wake for nothing");
    if (l.checks != old.live[old.cur & 1].checks) CHECK(w.hx.sck == !l.wake, "PD_SCK left at %d", w.hx.sck);
    if (compare) {
      g_nat = &n;
      n.t = std::max(n.t, t0);
      battery_ulp_run(&nat);
      battery_ulp_live_t &m = nat.live[nat.cur & 1];
      // With every DOUT low it reads as fast as it can: how often is a matter of speed.
      bool all_low = true;
      for (Hx::Stuck s : w.hx.stuck) all_low = all_low && s == Hx::LOW;
      if (all_low) m.late_reads = l.late_reads;
      const battery_ulp_timing_t &a = sh().ring[(l.checks - 1) % BATTERY_ULP_RING], &b = nat.ring[(m.checks - 1) % BATTERY_ULP_RING];
#define SAME(f) CHECK(l.f == m.f, "%s: ULP %lld, native %lld in run %u", #f, (long long) l.f, (long long) m.f, sh().runs)
      SAME(base); SAME(learn_sum); SAME(last); SAME(last_confirm); SAME(checks); SAME(timeouts); SAME(late_reads);
      SAME(false_wakes); SAME(slept); SAME(skip); SAME(has_base); SAME(has_last); SAME(has_confirm); SAME(learn_n);
      SAME(faults_in_row); SAME(fault_told); SAME(missing); SAME(wake); SAME(step_n);
#undef SAME
      CHECK(l.checks == 0 || (a.delta == b.delta && a.outcome == b.outcome), "log: %d/%d %u/%u", a.delta, b.delta, a.outcome, b.outcome);
      CHECK(sh().cur == nat.cur && sh().runs == nat.runs && sh().awake_runs == nat.awake_runs && w.stopped == n.stopped, "run counts");
    }
    g_tot.runs++;
    g_tot.instructions += emu.instret;
  }
  void next() {  // the ULP timer: a period after the halt
    w.t = n.t = std::max(w.t, n.t) + period;
  }
  void runs(int count) { for (int i = 0; i < count; i++) { run(); next(); } }
  /** The main CPU has heard the wake and gone back to sleep. */
  void heard() {
    config([](battery_ulp_shared_t &s) { s.live[s.cur & 1].wake = 0; });
    both([](World &x) { x.hx.set_sck(x.t, 1); });
    next();
  }
  ~Rig() {
    if (!total) return;
    const Hx &h = w.hx;
    g_tot.max_high = std::max(g_tot.max_high, h.max_high), g_tot.min_high = std::min(g_tot.min_high, h.min_high);
    g_tot.min_low = std::min(g_tot.min_low, h.min_low), g_tot.min_t1 = std::min(g_tot.min_t1, h.min_t1);
    g_tot.reads += h.total_reads;
    g_tot.low_sp = std::min(g_tot.low_sp, emu.low_sp);
    g_tot.ran.resize(emu.ran.size());
    for (size_t i = 0; i < emu.ran.size(); i++) g_tot.ran[i] |= emu.ran[i];
  }
};
static double ms(int64_t cycles) { return (double) cycles / MS; }
static double us(int64_t cycles) { return cycles / 17.5; }

// ---------------------------------------------------------------- scenarios

static void idle() {
  for (bool sps80 : {false, true}) {
    Rig r(sps80);
    r.noise = 3;
    int64_t lo = NEVER, hi = 0;
    uint64_t instr = 0, work = 0;
    for (int i = 0; i < 3000; i++) {
      r.run();
      lo = std::min(lo, r.run_cycles), hi = std::max(hi, r.run_cycles);
      instr = r.emu.instret, work = r.emu.cycles - r.emu.skipped;
      r.next();
    }
    const battery_ulp_live_t l = r.live();
    CHECK(l.checks == 3000 && !l.wake && l.false_wakes == 0 && l.timeouts == 0 && l.learn_n == 8, "%u checks", l.checks);
    CHECK(std::llabs(l.base - q_of(counts_of(5000))) < q_of(COEF * 0.003), "base moved");
    printf("  %d SPS: 3000 checks, no wake; %.2f to %.2f ms (%lld to %lld cycles) a check; without the waiting about %llu instructions, %llu cycles\n",
           sps80 ? 80 : 10, ms(lo), ms(hi), (long long) lo, (long long) hi, (unsigned long long) instr, (unsigned long long) work);
  }
}

static void cat() {
  // From conversion k of check 21 on: before it, or while the program is reading.
  for (bool sps80 : {false, true})
    for (int k = 0; k < 4; k++) {
      Rig r(sps80);
      r.grams = [=](int n, int c) { return n > 21 || (n == 21 && c >= k) ? 9200 : 5000; };
      int run = 0;
      while (!r.live().wake && run < 30) { r.run(); r.next(); run++; }
      const battery_ulp_live_t l = r.live();
      const int want = k <= 1 ? 21 : 22;
      CHECK(l.wake == BATTERY_ULP_WAKE_VISIT && run == want && r.w.wakes.size() == 1, "conversion %d: woke at check %d", k, run);
      CHECK(l.wake_tick - l.power_tick < (sps80 ? 136 * 90 : 136 * 710), "took %llu ticks", (unsigned long long) (l.wake_tick - l.power_tick));
      // Not heard: it asks again each run, and leaves the HX711s on.
      r.runs(3);
      CHECK(r.w.wakes.size() == 4 && r.w.hx.sck == 0 && r.live().checks == (uint32_t) want, "%zu wakes", r.w.wakes.size());
    }
  // Only one reading, or off again to the other side: no wake.
  for (double third : {5000.0, 800.0}) {
    Rig r;
    r.grams = [=](int n, int c) { return n != 5 ? 5000 : c == 1 ? 9200 : c == 2 ? third : 5000; };
    r.runs(8);
    CHECK(r.live().false_wakes == 1 && r.w.wakes.empty(), "%u false", r.live().false_wakes);
  }
  printf("  woke in the same check, or the next if it came after the reading\n");
}

/** A change of 30-99 g: a wake once it has lasted, if the main CPU allows that. */
static void step() {
  auto rig = [](Rig &r, int checks) { r.config([=](battery_ulp_shared_t &s) { s.cfg.step_checks = checks, s.cfg.has_offset = 1; }); };
  for (double g : {-60.0, 45.0, 0.0}) {
    Rig r;
    rig(r, BATTERY_ULP_STEP_CHECKS);
    r.grams = [=](int n, int) { return n > 20 ? 5000 + g : 5000; };
    int run = 0;
    while (!r.live().wake && run < 60) { r.run(); r.next(); run++; }
    CHECK(run == (g ? 20 + BATTERY_ULP_STEP_CHECKS : 60) && r.live().wake == (g ? BATTERY_ULP_WAKE_STEP : 0), "%.0f g: woke at check %d", g, run);
  }
  {  // Back in between, or to the other side: it starts again.
    Rig r;
    rig(r, BATTERY_ULP_STEP_CHECKS);
    r.grams = [](int n, int) { return n % 6 ? 5060 : n % 12 ? 5000 : 4940; };
    r.runs(100);
    CHECK(r.w.wakes.empty(), "woke");
  }
  {  // Not allowed.
    Rig r;
    rig(r, 0);
    r.grams = [](int n, int) { return n > 20 ? 4940 : 5000; };
    r.runs(100);
    CHECK(r.w.wakes.empty() && r.live().step_n == -BATTERY_ULP_STEP_CHECKS, "woke, or %d", r.live().step_n);
  }
  for (bool known : {true, false}) {  // from the first check on: no baseline, unless the offset isn't known
    Rig r(false, 5000, false);
    rig(r, 0);
    r.config([=](battery_ulp_shared_t &s) { s.cfg.has_offset = known; });
    r.grams = [](int, int) { return 4940; };
    r.runs(3);
    CHECK(r.live().has_base == !known, "baseline %d", r.live().has_base);
  }
  printf("  woke at the %dth check in a row, not before, and not if it isn't allowed\n", BATTERY_ULP_STEP_CHECKS);
}

static void threshold() {
  int n = 0, woke = 0;
  for (int sign : {1, -1})
    for (int off : {-1, 0, 1})
      for (int confirm : {-1, 0, 1})
        for (battery_ulp_q frac : {0, 1, -1}) {  // the threshold itself, 1/256 of a count off
          Rig r;
          r.noise = 0;
          r.config([=](battery_ulp_shared_t &s) {
            for (int32_t &t : s.cfg.trim) t = 1 << 24;
            s.cfg.wake = 2000 * 256 + frac;
            s.live[0].base = 100000 * 256;
          });
          auto sample = [=](int, int k, int c) {
            const int sum = 100000 + sign * (2000 + (k == 1 ? off : confirm));
            return sum / 4 + (c < sum % 4);
          };
          r.both([&](World &x) { x.hx.sample = sample; });
          r.run();
          const bool want = off * 256 >= frac && confirm * 256 >= frac;
          CHECK((r.live().wake == BATTERY_ULP_WAKE_VISIT) == want, "%+d counts, then %+d: wake %d", off, confirm, r.live().wake);
          n++, woke += want;
        }
  // The limits of what the scale can read, to the count.
  for (int edge : {0, 1})
    for (int off : {-1, 0, 1}) {
      Rig r;
      r.noise = 0;
      r.config([](battery_ulp_shared_t &s) {
        for (int32_t &t : s.cfg.trim) t = 1 << 24;
        s.cfg.lo = -3000 * 256, s.cfg.hi = 250000 * 256;
        s.live[0].base = 100000 * 256;
      });
      const int sum = (edge ? 250000 : -3000) + off;
      r.both([&](World &x) { x.hx.sample = [=](int, int, int c) { return (sum >> 2) + (c < (sum & 3)); }; });
      r.run();
      CHECK((r.live().timeouts == 1) == (edge ? off > 0 : off < 0), "limit %d %+d", edge, off);
      n++;
    }
  printf("  %d cases at the wake threshold and the scale's limits, to one count: all as intended (%d wake)\n", n, woke);
}

static void drift() {
  for (double per_check : {0.004, -0.004, 0.9}) {
    Rig r(true);
    r.grams = [=](int n, int) { return 5000 + per_check * n; };
    r.runs(5000);
    const double base = (r.live().base / 256.0 - TARE) / COEF * 1000, now = 5000 + per_check * 5000;
    CHECK(r.w.wakes.empty() && std::fabs(base - now) < std::fabs(per_check) * 5 + 1, "base %.1f, scale %.1f", base, now);
  }
  Rig r(true);  // too fast to follow: more than 30 g a check stays behind, and then wakes
  r.grams = [](int n, int) { return 5000 + 33.0 * n; };
  while (!r.live().wake && r.w.hx.powerups < 20) { r.run(); r.next(); }
  CHECK(r.live().wake == BATTERY_ULP_WAKE_VISIT && r.live().checks == 4, "woke at check %u", r.live().checks);
  printf("  7, -7 and 1620 g/h followed without a wake; 33 g a check wakes at the 4th\n");
}

static void broken() {
  int64_t longest = 0;
  for (bool sps80 : {false, true})
    for (int cells = 1; cells < 16; cells++)
      for (Hx::Stuck how : {Hx::HIGH, Hx::LOW}) {
        Rig r(sps80);
        r.runs(3);
        r.both([&](World &x) { for (int c = 0; c < 4; c++) if (cells >> c & 1) x.hx.stuck[c] = how; });
        r.run();
        longest = std::max(longest, r.run_cycles);
        const battery_ulp_live_t l = r.live();
        CHECK(l.wake == BATTERY_ULP_WAKE_FAULT && l.missing == cells && r.w.wakes.size() == 1, "cells %x: missing %x", cells, l.missing);
        r.heard();
        // Told once; from the third fault on every 30th run only.
        r.runs(2 + 29 + 1 + 29 + 1);
        CHECK(r.w.wakes.size() == 1 && r.live().timeouts == 5 && r.live().checks == 8, "%u checks", r.live().checks);
        r.both([](World &x) { for (auto &s : x.hx.stuck) s = Hx::FINE; });
        r.runs(30);
        CHECK(r.live().faults_in_row == 0 && r.live().skip == 0, "mended: %u in a row, %u to skip", r.live().faults_in_row, r.live().skip);
      }
  // It breaks during a read, at any pulse: never a wake for a visit, or a changed baseline.
  int faults = 0;
  for (int pulse = 1; pulse <= 25; pulse++)
    for (int read = 1; read <= 2; read++)
      for (Hx::Stuck how : {Hx::HIGH, Hx::LOW}) {
        Rig r(true);
        r.compare = false;
        struct Breaks : World {
          int pulse, read, cell; Hx::Stuck how;
          uint32_t inputs() override {
            if (hx.powerups == 2 && hx.reads == read - 1 && hx.pulses >= pulse) hx.stuck[cell] = how;
            return World::inputs();
          }
        } b;
        (World &) b = r.w;
        b.pulse = pulse, b.read = read, b.how = how, b.cell = pulse % 4;
        r.emu.bus = &b;
        const battery_ulp_q base = r.live().base;
        r.emu.run();
        b.t += r.period;
        const battery_ulp_q base1 = r.live().base;
        r.emu.run();
        CHECK(r.live().wake != BATTERY_ULP_WAKE_VISIT, "a visit from a cell that broke at pulse %d of read %d", pulse, read);
        CHECK(std::llabs(r.live().base - base1) < q_of(COEF * 0.03) && base, "baseline moved");
        faults += r.live().wake == BATTERY_ULP_WAKE_FAULT;
        b.hx.total_reads = 0;
      }
  // The counter of faults in a row stays at 255.
  Rig r(true);
  r.config([](battery_ulp_shared_t &s) { s.live[0].faults_in_row = 253; s.live[0].fault_told = 1; s.cfg.fault_skip = 0; });
  r.both([](World &x) { x.hx.stuck[2] = Hx::HIGH; });
  r.runs(6);
  CHECK(r.live().faults_in_row == 255, "%u", r.live().faults_in_row);
  printf("  every set of cells missing (DOUT high) or stuck low: one wake, the right cells, then every 30th run; longest check %.0f ms\n"
         "  breaking inside a read: no false visit in 100 cases (%d reported at once)\n", ms(longest), faults);
}

static void late() {
  int again = 0;
  for (bool garble : {false, true})
    for (int read = 1; read <= 3; read++)
      for (int cell = 0; cell < 4; cell++)
        for (int pulse = 1; pulse <= 25; pulse++) {
          Rig r(pulse & 1);
          r.grams = [=](int n, int) { return read == 3 && n == 2 ? 9000 : 5000; };
          r.both([&](World &x) {
            x.hx.garble = garble;
            x.hx.late = [=](int n, int rd, int c) { return n == 2 && rd == read && c == cell ? pulse : 0; };
          });
          // Another conversion with every bit different, to be seen if it is believed.
          r.runs(3);
          CHECK(r.live().late_reads == 1 && r.live().timeouts == 0, "%u late", r.live().late_reads);
          CHECK((r.live().wake == BATTERY_ULP_WAKE_VISIT) == (read == 3), "wake %d", r.live().wake);
          again++;
        }
  // Four oscillators that differ, and phases left to themselves, for many checks:
  // any mix of two conversions would be far off.
  std::mt19937 rng(5);
  uint32_t seen = 0, timeouts = 0;
  for (int i = 0; i < 400; i++) {
    Rig r(i & 1);
    r.compare = false;
    r.noise = 0;
    r.w.hx.garble = true;
    for (auto &c : r.w.hx.chip) c.pace = 0.8 + 0.4 * (rng() % 1000) / 1000;
    r.w.hx.sample = [](int, int k, int c) { const int v = (int) (counts_of(5000) / 4 / TRIM[c]); return k & 1 ? v ^ 7 : v; };
    r.runs(10);
    const battery_ulp_live_t l = r.live();
    CHECK(!l.wake && std::llabs(l.last - q_of(counts_of(5000))) < 60 * 256, "believed a mix");
    seen += l.late_reads, timeouts += l.timeouts;
  }
  CHECK(timeouts == 0, "%u timeouts", timeouts);
  // Always late: a fault, not an endless loop.
  for (bool sps80 : {false, true}) {
    Rig r(sps80);
    r.both([](World &x) { x.hx.late = [](int, int, int c) { return c == 1 ? 25 : 0; }; });
    r.run();
    CHECK(r.live().wake == BATTERY_ULP_WAKE_FAULT && r.live().missing == 2 && ms(r.run_cycles) < 610, "%.0f ms", ms(r.run_cycles));
  }
  printf("  a conversion ending at any pulse of any read: read again, %d cases; oscillators +/-20 %%: %u late in 4000 checks, none believed\n", again, seen);
}

/** The program and the C code on random samples. */
static void same() {
  std::mt19937 rng(20261223);
  std::uniform_real_distribution<double> u(0, 1);
  int checks = 0, visits = 0, steps = 0, faults = 0, falses = 0, lates = 0;
  for (int s = 0; s < 1200; s++) {
    Rig r(s & 1, 3000 + 4000 * u(rng), s % 3);
    const double noise = 3 * u(rng) * u(rng) * 10, base = 3000 + 4000 * u(rng), d = u(rng) - 0.5;
    const uint32_t seed = rng();
    r.noise = noise;
    r.config([&](battery_ulp_shared_t &c) {
      c.cfg.wake = q_of((0.03 + 0.2 * u(rng)) * COEF) * 0 + q_of((0.03 + 0.001 * (seed % 200)) * COEF);
      c.cfg.has_warm = s % 5 != 0;
      c.cfg.has_offset = s % 2;
      c.cfg.step_checks = s % 4 ? BATTERY_ULP_STEP_CHECKS : 0;
      c.cfg.has_first_ref = s % 7 != 0;
      c.cfg.learn_tick = (seed >> 8) % 10000000;
      c.cfg.warm = c.cfg.first_ref = q_of(counts_of(base));
      if (c.live[0].has_base) c.live[0].base = c.live[1].base = q_of(counts_of(base));
      if (s % 11 == 0) for (int i = 0; i < 4; i++) c.cfg.trim[i] = (int32_t) ((seed >> i) % 3 ? 100.0 * (1 << 24) : -100.0 * (1 << 24));
    });
    r.grams = [=](int n, int k) {
      double g = base + d * n;
      const uint32_t h = hash32(n, 77, seed), e = hash32(n, k, seed);
      if (n / 40 % 2) g += (int) (seed % 160) - 80;      // scooped or topped up a little
      if (h % 40 == 0) g += (int) (h >> 8) % 400;       // a nudge, for one check
      if (h % 97 == 0) g += 4000;                       // a cat
      if (e % 60 == 0) g += (int32_t) e / 100000.0;     // a wild reading
      if (h % 53 == 0) g = h & 64 ? 1e6 : -1e6;         // out of range, clipped
      return g;
    };
    r.both([&](World &x) {
      x.hx.garble = s & 2;
      x.hx.late = [=](int n, int rd, int c) { const uint32_t h = hash32(n, rd * 4 + c, seed ^ 99); return h % 50 == 0 ? 1 + (int) (h >> 8) % 25 : 0; };
    });
    for (int i = 0; i < 160; i++) {
      const uint32_t h = hash32(i, 5, seed);
      r.both([&](World &x) { for (int c = 0; c < 4; c++) x.hx.stuck[c] = h % 30 == 0 && h >> (8 + c) & 1 ? (h & 4096 ? Hx::HIGH : Hx::LOW) : Hx::FINE; });
      r.run();
      if (r.live().wake) {
        steps += r.live().wake == BATTERY_ULP_WAKE_STEP;
        visits += r.live().wake == BATTERY_ULP_WAKE_VISIT, faults += r.live().wake == BATTERY_ULP_WAKE_FAULT;
        r.heard();
        if (h & 1) r.config([](battery_ulp_shared_t &c) { c.live[c.cur & 1].fault_told = 0; });
      } else {
        r.next();
      }
    }
    checks += r.live().checks, falses += r.live().false_wakes, lates += r.live().late_reads;
    if (g_scenario_fails > 3) break;
  }
  printf("  %d random checks, every result equal to the native C code's to the last bit: %d visits, %d steps, %d faults, %d false, %d late\n",
         checks, visits, steps, faults, falses, lates);
  CHECK(checks > 100000 && visits > 500 && steps > 500 && faults > 500 && falses > 500 && lates > 1000, "too little happened");
}

enum Kind { IDLE_CHECK, CAT_CHECK, FAULT_CHECK, SKIP_RUN, KINDS };
static const char *const KIND[] = {"idle", "cat", "fault", "left out"};
static void prepare(Rig &r, Kind k) {
  r.compare = false;
  r.runs(12);  // so that the log has gone round
  if (k == CAT_CHECK) r.grams = [](int, int) { return 9000; };
  if (k == FAULT_CHECK) r.w.hx.stuck[1] = Hx::HIGH;
  if (k == SKIP_RUN) r.config([](battery_ulp_shared_t &s) { s.live[s.cur & 1].skip = 5; });
}
struct Saved {
  std::vector<uint8_t> mem;
  int64_t t;
  Hx hx;
  explicit Saved(Rig &r) : mem(r.emu.mem, r.emu.mem + Emu::MEM), t(r.w.t), hx(r.w.hx) {}
  void restore(Rig &r) const {
    memcpy(r.emu.mem, mem.data(), Emu::MEM);
    r.w.t = t, r.w.hx = hx, r.w.wakes.clear(), r.w.wakes_at = r.w.up_at = NEVER, r.w.lost = 0;
  }
};

/** The main CPU stops the program before any instruction. */
static void cut() {
  int torn8 = 0, torn7 = 0, stops = 0, first = -1;
  int64_t from = 0, until = 0;
  for (int k = 0; k < KINDS; k++) {
    Rig r(true);
    prepare(r, (Kind) k);
    r.config([](battery_ulp_shared_t &c) { for (uint32_t j = 0; j < 8; j++) c.ring[j] = {j + 1, j + 11, (int32_t) j + 21, j + 31}; });
    const Saved s(r);
    const battery_ulp_shared_t old = r.sh();
    r.run();
    const battery_ulp_live_t done = r.live();
    const battery_ulp_shared_t end = r.sh();
    const int64_t n = (int64_t) r.emu.instret;
    CHECK(memcmp(&done, &old.live[old.cur], sizeof done), "the run did nothing");
    int before = 0, after = 0;
    for (int64_t i = 0; i < n; i++) {
      s.restore(r);
      r.emu.stop_at = i;
      try { r.emu.run(); CHECK(false, "not stopped"); } catch (Stopped &) {}
      const battery_ulp_live_t l = r.live();
      const bool is_old = !memcmp(&l, &old.live[old.cur], sizeof l), is_new = !memcmp(&l, &done, sizeof l);
      CHECK(is_old || is_new, "%s, stopped before instruction %lld: half written", KIND[k], (long long) i);
      before += is_old, after += is_new;
      const battery_ulp_shared_t &ref = is_old ? old : end;
      for (int kept : {8, 7})
        for (uint32_t j = l.checks - kept; j != l.checks; j++)
          if (memcmp(&r.sh().ring[j % 8], &ref.ring[j % 8], sizeof ref.ring[0])) {
            (kept == 8 ? torn8 : torn7)++;
            if (kept == 8 && k == IDLE_CHECK) { if (first < 0) from = r.w.t - s.t; until = r.w.t - s.t; first = (int) i; }
            break;
          }
      stops++;
    }
    r.emu.stop_at = -1;
    CHECK(before && after, "%s: %d before, %d after", KIND[k], before, after);
  }
  CHECK(torn7 == 0, "the last 7 log entries: torn in %d", torn7);
  printf("  stopped before each of %d instructions (idle, cat, fault, left out): results always whole\n", stops);
  printf("  the last 7 log entries, which collect() reads, are whole in all of them; an 8th would be half overwritten in %d\n"
         "    (idle check at 80 SPS: from %.1f to %.1f ms after its start)\n", torn8, ms(from), ms(until));
}

/** The main CPU wakes by itself at any moment, and the program carries on until it is stopped. */
static void awkward() {
  int moments = 0, heard = 0, unheard = 0, crossed = 0;
  double most = 0;
  for (int k = 0; k < 3; k++) {
    Rig r(true);
    prepare(r, (Kind) k);
    const Saved s(r);
    std::vector<int64_t> at;
    r.w.trace = &at;
    r.run();
    r.w.trace = nullptr;
    const battery_ulp_live_t done = r.live();
    const int64_t plain = r.run_cycles;
    for (int64_t t = s.t; t < r.w.t; t += 5003) at.push_back(t);  // the waiting, too
    for (int64_t t : at) {
      s.restore(r);
      const uint32_t aw = r.sh().awake_runs;
      r.w.wakes_at = t;
      r.w.up_at = t + 3 * MS;
      r.run();
      const battery_ulp_live_t l = r.live();
      // It may wake between the look at the ready bit and the request: harmless, it is up.
      CHECK(aw == 0 && r.w.lost <= (done.wake != 0), "asked while it could not be heard");
      crossed += r.w.lost;
      CHECK(l.wake == done.wake && l.base == done.base && l.checks == done.checks && l.last == done.last, "%s: another result", KIND[k]);
      if (done.wake) (r.w.wakes.empty() ? unheard : heard)++;
      else CHECK(r.w.wakes.empty(), "a wake for nothing");
      most = std::max(most, ms(r.run_cycles - plain));
      moments++;
    }
  }
  CHECK(most < 5.1, "%.2f ms longer", most);
  CHECK(crossed <= 20, "%d", crossed);
  CHECK(heard && unheard, "%d heard, %d not", heard, unheard);
  // Ready only some time after the request is due: asked once it is, within 5 ms.
  for (double delay : {0.5, 2.0, 4.9, 5.2}) {
    Rig r(true);
    prepare(r, CAT_CHECK);
    const Saved s(r);
    r.run();
    const int64_t asked = r.w.wakes.at(0);
    s.restore(r);
    r.w.ready_at = asked + (int64_t) (delay * MS);
    r.run();
    CHECK(r.w.wakes.size() == (delay < 5), "ready after %.1f ms: %zu", delay, r.w.wakes.size());
    r.next();
    r.run();
    // Not ready within 5 ms: asked all the same, here in vain, and again by the next run.
    CHECK(r.w.wakes.size() == (delay < 5) + 1u && r.w.lost == (delay > 5), "the next run");
  }
  printf("  %d moments: same results; a request only while it can be heard, else kept for the main CPU to find; at most %.2f ms longer\n"
         "  (in %d of them the main CPU woke between the look and the request, which then does nothing)\n", moments, most, crossed);
}

/** Runs that must not check. */
static void not_now() {
  // Up from the start: the pins are left alone; stops itself at the third run.
  Rig r;
  r.w.up_at = r.n.up_at = r.w.wakes_at = r.n.wakes_at = 0;
  r.runs(3);
  CHECK(r.live().checks == 0 && r.w.hx.powerups == 0 && r.w.hx.sck == 1 && r.w.stopped == 1, "%d stops", r.w.stopped);
  // Memory that isn't ours: stops at once.
  Rig x;
  x.config([](battery_ulp_shared_t &s) { s.layout = 0; });
  x.run();
  CHECK(x.w.stopped == 1 && x.sh().runs == 0 && x.w.hx.powerups == 0, "runs %u", x.sh().runs);
  // Not before start_tick.
  Rig y;
  y.config([&](battery_ulp_shared_t &s) { s.cfg.start_tick = y.w.ticks() + 136 * 5000; });
  y.runs(4);
  CHECK(y.live().checks == 1, "%u checks", y.live().checks);
  printf("  main CPU up: pins left alone, stops itself at the 3rd run; memory not ours: stops at once; no check before start_tick\n");
}

/** The status bits don't mean what the program thinks. */
static void wrong_status() {
  struct { uint32_t st; const char *what; } cases[] = {
      {RDY, "ready 1, idle 0 (as intended)"}, {RDY | UP, "ready 1, idle 1"}, {UP, "ready 0, idle 1"}, {0, "ready 0, idle 0"}};
  for (auto &c : cases) {
    Rig r;
    r.w.forced = r.n.forced = c.st;
    r.grams = [](int n, int) { return n > 5 ? 9000 : 5000; };
    int i = 0;
    for (; i < 100 && !r.w.stopped; i++) { r.run(); r.next(); }
    const battery_ulp_live_t l = r.live();
    printf("  %-30s %3u checks in %3d runs, cat %s, %zu requests to wake%s\n", c.what, l.checks, i,
           l.wake ? "seen" : "not seen", r.w.wakes.size() + r.w.lost, r.w.stopped ? ", stopped itself" : "");
    if (c.st & RDY) CHECK(l.wake == BATTERY_ULP_WAKE_VISIT && r.w.wakes.size() == 95, "%zu", r.w.wakes.size());
    if (c.st == UP) CHECK(l.checks == 0 && i == 3 && r.w.hx.powerups == 0, "%u checks", l.checks);
    if (c.st == 0) CHECK(l.wake == BATTERY_ULP_WAKE_VISIT && r.w.lost == 95, "asked %d times", r.w.lost);
  }
}

static void wraps() {
  int n = 0;
  // The low half of the RTC timer rolls over somewhere in a check.
  for (Kind k : {IDLE_CHECK, CAT_CHECK, FAULT_CHECK}) {
    Rig r(true);
    prepare(r, k);
    const Saved s(r);
    r.run();
    const battery_ulp_live_t done = r.live();
    const uint32_t took = r.sh().ring[(done.checks - 1) % 8].check_ticks;
    const uint64_t t0 = s.t * 34 / 4375, t1 = r.w.ticks();
    for (uint64_t at = t0; at <= t1 + 2; at += k == FAULT_CHECK ? 97 : 3) {
      s.restore(r);
      r.w.tick0 = 0x500000000ull - at;
      r.run();
      const battery_ulp_live_t l = r.live();
      CHECK(l.wake == done.wake && l.base == done.base && l.timeouts == done.timeouts && l.missing == done.missing, "wrap at %llu", (unsigned long long) at);
      const int64_t more = (int64_t) r.sh().ring[(l.checks - 1) % 8].check_ticks - took;
      CHECK(std::llabs(more) < 2, "check of %lld ticks more", (long long) more);
      CHECK(!l.wake || l.wake_tick > 0x4FFFF0000ull, "wake_tick");
      n++;
    }
    r.w.tick0 = 0;
  }
  // The cycle counter rolls over while it waits for the RTC controller.
  for (uint32_t c = 0; c < 100000; c += 1999) {
    Rig r(true);
    r.w.forced = 0;
    r.config([](battery_ulp_shared_t &s) { s.live[0].wake = 1; });
    r.compare = false;
    r.emu.first_cycle = 0u - c;
    r.run();
    CHECK(ms(r.run_cycles) > 5 && ms(r.run_cycles) < 5.1, "waited %.2f ms", ms(r.run_cycles));
    n++;
  }
  // The RTC timer itself, 48 bits: 65 years.
  Rig r;
  r.w.tick0 = r.n.tick0 = 0xFFFFFFFFFFFF - 136 * 13000;
  r.config([&](battery_ulp_shared_t &s) { s.cfg.start_tick = r.w.ticks(); });
  r.runs(5);
  printf("  %d roll-overs of the timer's low half and the cycle counter: no effect. The whole timer (after 65 years): %u checks in 5 runs\n", n, r.live().checks);
  // The timer copied a tick late, as a read just after RTC_CNTL_TIME_UPDATE might find it.
  for (Kind k : {IDLE_CHECK, CAT_CHECK, FAULT_CHECK}) {
    Rig a(true), b(true);
    b.emu.late_latch = true;
    prepare(a, k), prepare(b, k);
    a.run(), b.run();
    const battery_ulp_live_t p = a.live(), q = b.live();
    CHECK(p.wake == q.wake && p.base == q.base && p.timeouts == q.timeouts, "%s", KIND[k]);
    printf("  timer value one reading old: %s check, same decision; it records %u ticks instead of %u\n", KIND[k],
           b.sh().ring[(q.checks - 1) % 8].check_ticks, a.sh().ring[(p.checks - 1) % 8].check_ticks);
  }
}

static void long_run() {
  Rig r;  // 10 SPS, every 2 s
  r.noise = 3;
  r.compare = false;
  r.config([](battery_ulp_shared_t &s) { s.cfg.learn_tick = 0; });
  const int64_t t0 = r.w.t;
  const double DAY = 86400;
  r.grams = [&](int n, int) { return 5000 + 20 * std::sin(n * 2.5 / DAY * 6.283); };  // day and night
  while (r.w.t - t0 < (int64_t) (7 * DAY * 1000 * MS)) {
    r.run();
    r.next();
    if (g_scenario_fails) break;
  }
  const battery_ulp_live_t l = r.live();
  CHECK(!l.wake && l.timeouts == 0 && l.false_wakes == 0 && l.checks == r.sh().runs, "%u checks", l.checks);
  const double avg = l.sum_check_ticks / 136.0 / l.checks;
  printf("  7 days, %u checks: no wake, fault or false alarm; %.1f ms on average\n", l.checks, avg);
  CHECK(avg > 499 && avg < 505, "%.1f", avg);
}

/** How far off the assumed speed may be. */
static void speed() {
  for (uint32_t wait : {0u, 1u, 2u, 4u, 8u, 16u, 32u, 64u}) {
    Rig r(true);
    r.emu.wait = wait;
    r.total = false;
    r.runs(20);
    const battery_ulp_live_t l = r.live();
    const Hx &h = r.w.hx;
    CHECK(wait > 32 || (l.checks == 20 && !l.wake && !l.late_reads), "wait %u: %u late", wait, l.late_reads);
    printf("  +%-2u cycles an access: PD_SCK high %.2f to %.2f us, low %.2f us or more; a check at 80 SPS %.2f ms, %llu cycles of it not waiting\n",
           wait, us(h.min_high), us(h.max_high), us(h.min_low), ms(r.run_cycles), (unsigned long long) (r.emu.cycles - r.emu.skipped));
  }
}

/** Jumping over the waiting changes nothing: the same runs with every instruction played. */
static void no_skip() {
  uint64_t n = 0;
  for (int k = 0; k < 6; k++) {
    Rig a(k & 1), b(k & 1);
    b.emu.skip = false;
    for (Rig *r : {&a, &b}) {
      r->compare = false;
      r->noise = 3;
      r->grams = [=](int p, int) { return p > 6 && k >= 4 ? 9000 : 5000; };
      if (k >= 2 && k < 4) r->w.hx.stuck[k] = Hx::HIGH;
      r->w.hx.late = [](int p, int rd, int) { return p == 3 && rd == 1 ? 7 : 0; };
    }
    for (int i = 0; i < 8; i++) {
      a.run(), b.run();
      CHECK(a.w.t == b.w.t && !memcmp(a.emu.mem, b.emu.mem, a.emu.bss_end()), "run %d of %d: %lld and %lld", i, k, (long long) a.w.t, (long long) b.w.t);
      n += b.emu.instret;
      a.next(), b.next();
    }
  }
  printf("  48 runs with and without: same memory and same time to the cycle; %llu instructions played\n", (unsigned long long) n);
}

// ---------------------------------------------------------------- main

int main(int argc, char **argv) {
  if (argc < 2) { printf("usage: sim_test ulp_main.elf [scenario ...]\n"); return 2; }
  g_elf = argv[1];
  struct { const char *name; void (*f)(); } all[] = {
      {"idle", idle}, {"cat", cat}, {"step", step}, {"threshold", threshold}, {"drift", drift}, {"broken", broken}, {"late", late},
      {"same", same}, {"cut", cut}, {"awkward", awkward}, {"not_now", not_now}, {"wrong_status", wrong_status}, {"wraps", wraps},
      {"long_run", long_run}, {"speed", speed}, {"no_skip", no_skip}};
  int done = 0;
  for (auto &s : all) {
    bool want = argc == 2;
    for (int i = 2; i < argc; i++) want = want || !strcmp(argv[i], s.name);
    if (!want) continue;
    g_scenario_fails = 0;
    printf("%s\n", s.name);
    try { s.f(); } catch (std::exception &e) { g_fails++, g_scenario_fails++; printf("  FAULT: %s\n", e.what()); }
    if (g_scenario_fails) printf("  %s: %d FAILED\n", s.name, g_scenario_fails);
    fflush(stdout);
    done++;
  }
  if (g_tot.reads && !g_fails) {
    printf("%lld runs, %.1f million instructions; %lld reads of 25 pulses\n", (long long) g_tot.runs, g_tot.instructions / 1e6, (long long) g_tot.reads);
    printf("PD_SCK high %.2f to %.2f us, low %.2f us or more, first pulse %.2f us or more after DOUT; ", us(g_tot.min_high), us(g_tot.max_high), us(g_tot.min_low), us(g_tot.min_t1));
    printf("stack %u bytes, %u never used\n", 4096 - g_tot.low_sp, g_tot.low_sp - Emu(g_elf).bss_end());
  }
  printf(g_fails ? "%d CHECKS FAILED\n" : done ? "ALL OK\n" : "no such scenario\n", g_fails);
  return g_fails || !done;
}

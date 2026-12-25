// tools/battery/host_test/ulp_test.cpp as it is, but with the compiled ULP program
// (in the emulator) in the place of battery_ulp_run(): the main CPU's real code in
// battery_ulp.h and battery_power.h fills and reads the emulated RTC memory. Then
// tests of its own, for faults that sim_test once found.
#define BATTERY_ULP_WITH_CHECK
#include "battery_power.h"
#include "ulp_bus.h"

static void run_on_emu(battery_ulp_shared_t *sh);
#define battery_ulp_run run_on_emu
// That file's main() returns nothing, which only a main() may.
#define main() unused_main(); static void native_main()
#include "../host_test/ulp_test.cpp"
#undef main
#undef battery_ulp_run

static int64_t g_status = -1;  // the status register, if not what the main CPU is doing
static bool g_deaf;            // ... and whether a wake then does nothing

struct SuiteBus : Bus {
  uint64_t left = 0;  // of a nanosecond, in 1/35
  int64_t last_store = 0;
  void stored() override { last_store = g.ns; }
  void spend(uint64_t c) override {
    left += c * 2000;
    const int64_t ns = (int64_t) (left / 35);
    left %= 35;
    if (g.ns + ns >= g.cut_ns) { g.ns = std::max(g.ns, g.cut_ns); throw Stopped{}; }
    g.ns += ns;
  }
  uint32_t inputs() override {
    uint32_t in = 0;
    for (int c = 0; c < 4; c++) {
      assert(g_pad[DOUT[c]].rtc_mux && !g_pad[DOUT[c]].rtc_en);
      if (dout(c)) in |= 1u << DOUT[c];
    }
    return in;
  }
  void outputs(uint32_t set, uint32_t clear) override {
    assert((set | clear) == 1u << SCK);
    rtc_gpio_set_level(SCK, set != 0);
  }
  uint64_t ticks() override { return rtc_time_get(); }
  uint32_t low_power_state() override {
    return g_status >= 0 ? (uint32_t) g_status : battery_ulp_hal_main_asleep() ? ST_READY : ST_UP;
  }
  void wake_main() override { if (!g_deaf) battery_ulp_hal_wake_main(); }
  void timer_off() override { battery_ulp_hal_timer_stop(); }
  uint64_t quiet_cycles() override {
    if (g_off) return UINT64_MAX / 4;
    if (g_pad[SCK].level == 1) return 0;
    int64_t next = INT64_MAX;
    for (int c = 0; c < 4; c++) {
      if (g_chip[c].bit >= 0) return 0;
      if (!dead(c) && g_chip[c].ready_at > g.ns) next = std::min(next, g_chip[c].ready_at);
    }
    return next == INT64_MAX ? UINT64_MAX / 4 : (uint64_t) ((next - g.ns) * 35 / 2000);
  }
  uint64_t cycles_until(uint64_t tick) override {
    const int64_t at = (int64_t) (((__int128) tick * CAL * 1000) >> 19) - 1000;
    return at <= g.ns ? 0 : (uint64_t) ((at - g.ns) * 35 / 2000);
  }
};

static void run_on_emu(battery_ulp_shared_t *sh) {
  static SuiteBus bus;
  try {
    emu_run(bus, sh, sizeof *sh, g_battery_ulp_sck, sh->cfg.ready_ticks);
    // test_cut_off() looks for its last moments just before the program returns.
    // Here some 9 us of clearing up and halting follow the last result: leave them out.
    if (!g.wake_asked) g.ns = bus.last_store;
  } catch (Stopped &) {
    throw Cut{};
  } catch (Fault &f) {
    printf("FAULT: %s\n", f.what());
    exit(1);
  }
}

// ---------------------------------------------------------------- what sim_test found, with the main CPU's code

/** The log collect() copies when the program was stopped inside a check. */
static void test_log_of_a_cut_check() {
  reset_world(true, true);
  g_boot_ns = 0;
  fall_asleep(5000, settings());
  const int first = g.powerups;
  g.counts = [=](int n, int) { return g_to_counts(n - first > 12 ? 9000 : 5000 + (n - first)); };
  // The 13th check meets a cat; BOOT is pressed while it waits for the confirming reading.
  int64_t cut = 0;
  g_after_run = [&] { if (g_battery_ulp.live[g_battery_ulp.cur].checks == 12 && !cut) cut = g.ns + 2000000000 + 50000000 + 12500000 + 6000000; };
  const int64_t t0 = g.ns;
  sleep_through(g.ns + 40 * 1000000000LL);
  const int64_t at = cut - t0;
  reset_world(true, true);
  g_boot_ns = 0;
  fall_asleep(5000, settings());
  g.counts = [=, f = g.powerups](int n, int) { return g_to_counts(n - f > 12 ? 9000 : 5000 + (n - f)); };
  const int cause = sleep_through(g.ns + at);
  assert(start(cause) == Mode::MAINTENANCE);
  battery::State &s = battery::state();
  assert(s.st.checks == 12);
  const battery::Timing &t = s.ring[(s.ring_head + battery::RING - 8) % battery::RING];
  printf("stopped in the 13th check: the log says of the 5th: change %.0f g, outcome %u (it was about 1 g, outcome 0)\n",
         t.delta_g, t.outcome);
  assert(std::fabs(t.delta_g) < 100 && t.outcome == 0);
}

/** The status bits read something else in deep sleep than the program expects. */
static void test_wrong_status(int64_t status, bool deaf, int at_least, const char *what) {
  reset_world(false, true);
  battery::State &s = battery::state();
  g_status = status, g_deaf = deaf;
  fall_asleep(5000, settings());
  int missed = 0;
  const int64_t t0 = g.ns;
  // A cat for 3 minutes, 10 minutes into every half hour, for 12 hours.
  g.counts = [=](int, int) {
    const int64_t m = (g.ns - t0) / 60000000000LL % 30;
    return g_to_counts(m >= 10 && m < 13 ? 9000 : 5000);
  };
  int seen = 0;
  bool in_time[24] = {};
  while ((g.ns - t0) < 12 * 3600 * 1000000000LL) {
    const Mode m = run_until_up();
    const int64_t min = (g.ns - t0) / 60000000000LL;
    if (m == Mode::VISIT && min % 30 >= 10 && min % 30 < 13 && min / 30 < 24) in_time[min / 30] = true;
    battery::boot().mode = m;
    if (m == Mode::VISIT) g.ns += 240 * 1000000000LL;  // awake until the box is idle again
    fall_asleep(5000, settings());
  }
  for (bool b : in_time) (b ? seen : missed)++;
  printf("%s: %d of 24 cats seen in time in 12 h; ulp.failed %d, silent %u, the main CPU has taken over: %s\n", what, seen,
         s.ulp.failed, s.ulp.silent, s.ulp.failed >= battery::ulp::GIVE_UP_AFTER ? "yes" : "NO");
  g_status = -1, g_deaf = false;
  assert(seen >= at_least);
}

int main(int argc, char **argv) {
  if (argc < 2) { printf("usage: suite_on_emu ulp_main.elf [findings]\n"); return 2; }
  emu_load(argv[1]);
  if (argc < 3) {
    native_main();
    printf("PD_SCK high %.2f us at most in the last test; stack %u bytes\n", g_max_high_ns / 1e3, emu_stack_used());
    return 0;
  }
  test_log_of_a_cut_check();
  test_wrong_status(-1, false, 24, "status as intended");
  test_wrong_status(ST_UP, false, 18, "always \"awake\"");
  test_wrong_status(0, false, 24, "ready bit always 0, but a wake would work");
  // Two cats an hour: both are missed until the first heartbeat, none after it.
  test_wrong_status(0, true, 22, "ready bit always 0, and a wake does nothing");
  return 0;
}

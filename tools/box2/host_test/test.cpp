#include "idf_stub.h"
int64_t g_now_us; float g_weight_counts; int g_sck, g_bit;
float g_seq[8]; int g_seq_n, g_seq_i; bool g_dead;
int g_cause; jmp_buf g_sleep_jmp; uint64_t g_sleep_us;
int g_state; uint32_t g_cdata[4]; int g_late_n;
#include "box2_power.h"
#include <cassert>
#include <cmath>
// scale: 0 kg = 100000 counts, 20000 counts/kg -> 1 g = 20 counts
static const float TARE = 100000, COEF = 20000;
static float g_to_counts(float g) { return TARE + g / 1000.0f * COEF; }
// Run one boot; returns mode (CHECK if it slept)
static box2::Mode run_boot(float weight_g) {
  g_weight_counts = g_to_counts(weight_g);
  g_state = 0; g_bit = 0;
  box2::boot() = box2::Boot{};
  if (setjmp(g_sleep_jmp)) { g_now_us += g_sleep_us + 150000; return box2::Mode::CHECK; }
  box2::Mode m = box2::early_check({{1, 3, 7, 8}, 2, 4, 0});
  return m;
}
static void sleep_from_firmware(float warm_g) {
  box2::Settings set{TARE, COEF, 5000, 100, 3600, 0, true, true, {1.1f, 0.9f, 1.0f, 1.0f}};
  box2::before_sleep(set, warm_g);
  if (setjmp(g_sleep_jmp)) { g_now_us += g_sleep_us + 150000; return; }
  box2::enter_sleep(5000);
}
int main() {
  using box2::Mode;
  // power-on: maintenance
  g_cause = 0;
  assert(run_boot(5000) == Mode::MAINTENANCE);
  sleep_from_firmware(5000);  // warm level 5000 g
  g_cause = ESP_SLEEP_WAKEUP_TIMER;
  // cold offset +15 g: idle checks, offset ramps 7 -> 15 g over a minute
  int wakes = 0;
  for (int i = 1; i <= 40; i++) {
    float off = i < 12 ? 7 + 8 * i / 12.0f : 15;
    Mode m = run_boot(5000 + off);
    if (m != Mode::CHECK) { printf("unexpected wake %d at check %d\n", (int) m, i); wakes++; }
  }
  auto &s = box2::state();
  printf("after 40 idle checks: base %.1f, cold_off %.1f (learn_n %d), est_warm %.1f, checks %u\n",
         s.base_g, s.cold_off_g, s.learn_n, box2::boot().est_warm_g, s.st.checks);
  assert(wakes == 0 && std::fabs(s.cold_off_g - 15) < 0.5);
  // slow drift +10 g over 20 checks: no wake, est_warm follows
  for (int i = 1; i <= 20; i++) assert(run_boot(5015 + i * 0.5f) == Mode::CHECK);
  printf("after drift: base %.1f est_warm %.1f\n", s.base_g, box2::boot().est_warm_g);
  // 80 g change: no wake
  assert(run_boot(5025 + 80) == Mode::CHECK);
  // glitch: one sample -3046 g then normal -> false wake, sleep
  {
    // discard ok, second read glitched -3046 g, confirm normal: false wake, back to sleep
    uint32_t f0 = s.st.false_wakes;
    g_seq[0] = g_to_counts(5040); g_seq[1] = g_to_counts(5040 - 3046); g_seq[2] = g_to_counts(5040); g_seq_n = 3; g_seq_i = 0;
    assert(run_boot(5040) == Mode::CHECK);
    g_seq_n = 0;
    assert(s.st.false_wakes == f0 + 1);
    printf("glitch: false wake counted, slept\n");
  }
  // a conversion finishing mid-read (cell 3 DOUT low after it): sample dropped, the next one used, no wake
  {
    uint32_t l0 = s.st.late_reads;
    g_late_n = 1;
    assert(run_boot(5025) == Mode::CHECK);
    assert(s.st.late_reads == l0 + 1 && g_late_n == 0);
    printf("late read: dropped and retried, slept\n");
  }
  // cat steps in: 5.8 kg
  Mode m = run_boot(5025 + 5800);
  printf("cat: mode %s, wake reading %.0f, est_warm %.1f\n", box2::mode_str(m), box2::boot().wake_reading_g, box2::boot().est_warm_g);
  assert(m == Mode::VISIT);
  // firmware handles visit, goes to sleep with warm level +30 g pee (corrected)
  sleep_from_firmware(5010 + 30);
  assert(std::isnan(s.base_g));
  Mode m2 = run_boot(5040 + 7);
  printf("first check after visit: %s base %.1f (ref warm %.1f + cold %.1f)\n", box2::mode_str(m2), s.base_g, s.warm_g, s.cold_off_g);
  assert(m2 == Mode::CHECK);
  // lid lifted: -490 g
  assert(run_boot(5040 + 15 - 490) == Mode::VISIT);
  // heartbeat after an hour of idle
  sleep_from_firmware(4550);
  int hb = 0;
  for (int i = 0; i < 800 && !hb; i++) { if (run_boot(4550 + 15) == Mode::HEARTBEAT) hb = i + 1; }
  printf("heartbeat after %d checks (%.0f min)\n", hb, hb * 5 / 60.0);
  assert(hb > 640 && hb < 670);  // 64 checks before this stretch: 720 in all = 60 min
  char buf[256]; box2::summary(buf, sizeof buf); printf("%s\n", buf);
  char js[768]; box2::stats_json(js, sizeof js, NAN, NAN, -60); printf("%s\n", js);
  box2::log_ring(3);
  // HX711 missing: heartbeat (report), not maintenance
  g_dead = true; Mode md = run_boot(0); g_dead = false;
  assert(s.missing_mask == 0x0F);
  // a cell whose DOUT stays low after every read (shorted wire): times out too, no hang
  g_late_n = 1000; Mode ms = run_boot(4565); g_late_n = 0;
  printf("stuck-low cell: %s, missing mask 0x%X\n", box2::mode_str(ms), s.missing_mask);
  assert(ms == Mode::HEARTBEAT && s.missing_mask == 0x04);
  printf("dead HX711: %s, timeouts %u\n", box2::mode_str(md), s.st.timeouts);
  assert(md == Mode::HEARTBEAT);
  // warm-up correction share
  printf("share 0/5/20/45/60: %.2f %.2f %.2f %.2f %.2f\n", box2::warmup_share(0), box2::warmup_share(5), box2::warmup_share(20), box2::warmup_share(45), box2::warmup_share(60));
  printf("ALL OK\n");
}

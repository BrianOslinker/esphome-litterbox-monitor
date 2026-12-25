// The RTC watchdog that guards the sleeps of an update on probation, against a
// model of its registers and of what ESP-IDF 6.1.1 does on the way to sleep.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include "../../../components/battery_ota/sleep_watchdog.cpp"

rwdt_dev_t g_rwdt;
static rtc_sleep_config_t g_cfg;
static const uint32_t HZ = 136000;
extern "C" uint32_t rtc_clk_slow_freq_get_hz() { return HZ; }

/** rtc_sleep.c (esp32s3): this decides, whatever was set before. */
extern "C" void __real_rtc_sleep_init(rtc_sleep_config_t cfg) {
  g_cfg = cfg;
  g_rwdt.writable = true;
  rwdt_ll_set_pause_in_sleep_en(&g_rwdt, !cfg.rtc_wdt_en);
  g_rwdt.writable = false;
}

/** Seconds until the watchdog resets a chip that never wakes; 0 = never. */
static uint32_t reset_after_s() {
  rtc_sleep_config_t cfg{};
  cfg.deep_slp = 1;
  __wrap_rtc_sleep_init(cfg);
  assert(g_cfg.deep_slp);
  return g_rwdt.enabled && !g_rwdt.pause_in_sleep ? g_rwdt.ticks / HZ : 0;
}

int main() {
  using esphome::battery_ota::set_rtc_watchdog;
  // An accepted firmware sleeps without one.
  set_rtc_watchdog(0);
  assert(reset_after_s() == 0);
  // On probation: 10 min + 25 % + 1 min.
  set_rtc_watchdog(810000, true);
  assert(reset_after_s() == 810);
  // The one for a trial that hangs doesn't run during a sleep, nor after probation.
  set_rtc_watchdog(300000);
  assert(g_rwdt.enabled && reset_after_s() == 0);
  set_rtc_watchdog(810000, true);
  set_rtc_watchdog(0);
  assert(reset_after_s() == 0);
  printf("watchdog in sleep ok\nALL OK\n");
}

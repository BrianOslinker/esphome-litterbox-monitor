#include "sleep_watchdog.h"

#include <esp_attr.h>
#include <hal/rwdt_ll.h>
#include <hal/wdt_hal.h>
#include <soc/rtc.h>

namespace esphome::battery_ota {

// Read below while the flash may be off.
DRAM_ATTR static bool s_in_sleep = false;

void set_rtc_watchdog(uint32_t ms, bool in_sleep) {
  s_in_sleep = ms != 0 && in_sleep;
  wdt_hal_context_t wdt;
  wdt_hal_init(&wdt, WDT_RWDT, 0, false);  // also stops the bootloader's
  if (ms == 0) return;
  uint32_t ticks = static_cast<uint32_t>(static_cast<uint64_t>(ms) * rtc_clk_slow_freq_get_hz() / 1000);
  wdt_hal_write_protect_disable(&wdt);
  wdt_hal_config_stage(&wdt, WDT_STAGE0, ticks, WDT_STAGE_ACTION_RESET_RTC);
  if (in_sleep) rwdt_ll_set_pause_in_sleep_en(wdt.rwdt_dev, false);
  wdt_hal_enable(&wdt);
  wdt_hal_write_protect_enable(&wdt);
}

}  // namespace esphome::battery_ota

extern "C" {
void __real_rtc_sleep_init(rtc_sleep_config_t cfg);

/**
 * ESP-IDF's last step before sleeping (rtc_sleep.c) stops the watchdog for the
 * sleep, whatever we set, unless its configuration says otherwise. That comes
 * from CONFIG_ESP_SLEEP_ENABLE_RTC_WDT_IN_SLEEP alone, for every sleep. That
 * option also gives every sleep without a watchdog of its own one for its
 * length plus 1 s, in microseconds in 32 bits: a healthy box that sleeps longer
 * than 71 minutes would be reset. So this says it, only for a sleep we guard.
 * Linked in place of rtc_sleep_init() (--wrap, in __init__.py).
 */
void IRAM_ATTR __wrap_rtc_sleep_init(rtc_sleep_config_t cfg) {
  if (esphome::battery_ota::s_in_sleep) cfg.rtc_wdt_en = 1;
  __real_rtc_sleep_init(cfg);
}
}

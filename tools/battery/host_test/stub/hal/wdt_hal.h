#pragma once
// The RTC watchdog as far as sleep_watchdog.cpp uses it. wdt_hal_init() stops it
// and lets it pause in sleep, as ESP-IDF's does.
#include <cstdint>
struct rwdt_dev_t { bool enabled, pause_in_sleep, writable; uint32_t ticks; };
extern rwdt_dev_t g_rwdt;
struct wdt_hal_context_t { rwdt_dev_t *rwdt_dev; };
enum { WDT_RWDT, WDT_STAGE0, WDT_STAGE_ACTION_RESET_RTC };
inline void wdt_hal_init(wdt_hal_context_t *w, int, uint32_t, bool) { w->rwdt_dev = &g_rwdt; g_rwdt = {false, true, false, 0}; }
inline void wdt_hal_write_protect_disable(wdt_hal_context_t *) { g_rwdt.writable = true; }
inline void wdt_hal_write_protect_enable(wdt_hal_context_t *) { g_rwdt.writable = false; }
inline void wdt_hal_config_stage(wdt_hal_context_t *, int, uint32_t ticks, int) { if (g_rwdt.writable) g_rwdt.ticks = ticks; }
inline void wdt_hal_enable(wdt_hal_context_t *) { if (g_rwdt.writable) g_rwdt.enabled = true; }

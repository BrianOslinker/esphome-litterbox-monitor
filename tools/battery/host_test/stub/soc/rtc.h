#include "idf_stub.h"

// For sleep_watchdog.cpp: the two fields it and its test touch.
struct rtc_sleep_config_t { uint32_t deep_slp : 1, rtc_wdt_en : 1; };
extern "C" uint32_t rtc_clk_slow_freq_get_hz();
extern "C" void __wrap_rtc_sleep_init(rtc_sleep_config_t cfg);

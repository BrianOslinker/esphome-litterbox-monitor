#pragma once
#include <cstdint>
/** Microseconds since the start, moved by the test. */
inline int64_t &fake_timer_us() { static int64_t us = 1000000; return us; }
inline int64_t esp_timer_get_time() { return fake_timer_us(); }

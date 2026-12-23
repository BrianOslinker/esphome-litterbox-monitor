#pragma once
#include <cstdint>

namespace esphome::box2_ota {

/** The RTC watchdog resets the whole chip after `ms`; 0 turns it off. It stops during sleep unless `in_sleep`. */
void set_rtc_watchdog(uint32_t ms, bool in_sleep = false);

}  // namespace esphome::box2_ota

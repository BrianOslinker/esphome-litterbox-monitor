#pragma once
#include "wdt_hal.h"
inline void rwdt_ll_set_pause_in_sleep_en(rwdt_dev_t *d, bool on) { if (d->writable) d->pause_in_sleep = on; }

#pragma once
// One thread: the test calls ship() itself. Taking a lock twice would hang the box, so it aborts here.
#include <cstdint>
#include <cstdlib>
using TickType_t = uint32_t;
#define portMAX_DELAY 0xFFFFFFFFu
#define pdTRUE 1
#define pdMS_TO_TICKS(ms) (ms)

#pragma once
#include "FreeRTOS.h"
struct FakeLock { bool taken = false; };
using SemaphoreHandle_t = FakeLock *;
inline SemaphoreHandle_t xSemaphoreCreateMutex() { return new FakeLock; }
inline int xSemaphoreTake(SemaphoreHandle_t l, TickType_t) { if (l->taken) abort(); l->taken = true; return pdTRUE; }
inline int xSemaphoreGive(SemaphoreHandle_t l) { if (!l->taken) abort(); l->taken = false; return pdTRUE; }

#pragma once
#include "FreeRTOS.h"
using TaskHandle_t = void *;
inline int xTaskCreate(void (*)(void *), const char *, int, void *, int, TaskHandle_t *) { return pdTRUE; }
inline void xTaskNotifyGive(TaskHandle_t) {}
inline uint32_t ulTaskNotifyTake(int, TickType_t) { return 0; }

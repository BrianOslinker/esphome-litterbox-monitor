// Not firmware: times ESP-IDF's ulp_riscv_delay_us(), for calibrate.cpp.
#include "sdkconfig.h"
#include "ulp_riscv_register_ops.h"
#include "ulp_riscv_utils.h"
volatile uint32_t battery_ulp[16];  // in: microseconds; out: cycles
int main(void) {
  for (int i = 0; i < 12; i++) {
    const uint32_t us = battery_ulp[i], start = ulp_riscv_get_cpu_cycles();
    ulp_riscv_delay_us(us);
    battery_ulp[i] = ulp_riscv_get_cpu_cycles() - start;
  }
  return 0;
}

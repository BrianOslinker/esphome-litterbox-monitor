// Not firmware: times ESP-IDF's ulp_riscv_delay_us(), for calibrate.cpp.
#include "sdkconfig.h"
#include "ulp_riscv_register_ops.h"
#include "ulp_riscv_utils.h"
volatile uint32_t box2u[16];  // in: microseconds; out: cycles
int main(void) {
  for (int i = 0; i < 12; i++) {
    const uint32_t us = box2u[i], start = ulp_riscv_get_cpu_cycles();
    ulp_riscv_delay_us(us);
    box2u[i] = ulp_riscv_get_cpu_cycles() - start;
  }
  return 0;
}

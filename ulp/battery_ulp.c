// Battery box: the idle check on the ULP-RISC-V, while the main CPU stays in deep
// sleep. The logic is in battery_ulp_logic.h; this is its hardware. Built by
// ESPHome's esp32_ulp (litterbox-battery-ulp.yaml), started by battery_ulp.h.
//
// The pins are set up as RTC GPIOs by the main CPU, and only it changes who
// drives them: this program sets PD_SCK's level and reads the DOUTs. RATE stays
// at the level the main CPU left it on.

#include "sdkconfig.h"
#include "soc/rtc_cntl_reg.h"
#include "soc/rtc_io_reg.h"
#include "ulp_riscv_register_ops.h"
#include "ulp_riscv_utils.h"

#define BATTERY_ULP_WITH_CHECK
#include "battery_ulp_logic.h"

#if !CONFIG_IDF_TARGET_ESP32S3
#error "Written for the ESP32-S3: RTC GPIO numbers and registers"
#endif
#if CONFIG_ULP_RISCV_INTERRUPT_ENABLE
#error "An interrupt could hold PD_SCK high for long enough to power the HX711s down"
#endif

// The main CPU sees these as ulp_battery_ulp and ulp_battery_ulp_sck.
battery_ulp_shared_t battery_ulp;
/** 1 << PD_SCK's GPIO, in place for the RTC GPIO registers. */
uint32_t battery_ulp_sck;

static uint64_t battery_ulp_hal_ticks(void) {
  // As rtc_timer_ll_get_cycle_count().
  SET_PERI_REG_MASK(RTC_CNTL_TIME_UPDATE_REG, RTC_CNTL_TIME_UPDATE);
  const uint32_t lo = READ_PERI_REG(RTC_CNTL_TIME0_REG);
  return ((uint64_t) READ_PERI_REG(RTC_CNTL_TIME1_REG) << 32) | lo;
}

static inline __attribute__((always_inline)) uint32_t battery_ulp_hal_inputs(void) {
  return READ_PERI_REG(RTC_GPIO_IN_REG) >> RTC_GPIO_IN_NEXT_S;
}

static inline __attribute__((always_inline)) void battery_ulp_hal_sck(int level) {
  if (level) WRITE_PERI_REG(RTC_GPIO_OUT_W1TS_REG, battery_ulp_sck);
  else WRITE_PERI_REG(RTC_GPIO_OUT_W1TC_REG, battery_ulp_sck);
}

static bool battery_ulp_hal_main_asleep(void) {
  // ulp_instruction_set.rst (WAKE), and examples/system/ulp/ulp_fsm/ulp/main/ulp/wake_up.S
  const uint32_t st = READ_PERI_REG(RTC_CNTL_LOW_POWER_ST_REG);
  return (st & RTC_CNTL_RDY_FOR_WAKEUP) != 0 || (st & RTC_CNTL_MAIN_STATE_IN_IDLE) == 0;
}

static void battery_ulp_hal_wake_main(void) {
  // Asking before the RTC controller is ready may do nothing: wait for it. If the
  // bit still isn't there, ask all the same, as Espressif's RISC-V examples always
  // do, unless the main CPU is up. The next run asks again if it wasn't heard.
  const uint32_t start = ulp_riscv_get_cpu_cycles();
  while (!(READ_PERI_REG(RTC_CNTL_LOW_POWER_ST_REG) & RTC_CNTL_RDY_FOR_WAKEUP))
    if (ulp_riscv_is_timeout_elapsed(start, 5 * ULP_RISCV_CYCLES_PER_MS)) {
      if (!battery_ulp_hal_main_asleep()) return;
      break;
    }
  ulp_riscv_wakeup_main_processor();
}

static void battery_ulp_hal_timer_stop(void) { ulp_riscv_timer_stop(); }

int main(void) {
  battery_ulp_run(&battery_ulp);
  return 0;  // start.S halts the ULP; its timer starts it again
}

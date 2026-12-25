#pragma once
// What the emulated ULP is connected to. No ESP-IDF headers here, so that
// suite_on_emu.cpp can use it beside the host tests' stubs.
#include <cstdint>
#include <stdexcept>

struct Fault : std::runtime_error { using std::runtime_error::runtime_error; };
struct Stopped {};  // the main CPU stopped the ULP

static const double CYCLES_PER_US = 17.5;  // [TRM] and ulp_riscv_cpu_freq_shared.h

/** What the ULP is connected to. */
struct Bus {
  virtual ~Bus() = default;
  virtual void spend(uint64_t cycles) = 0;  // time passes; may throw Stopped
  virtual uint32_t inputs() = 0;            // levels of the RTC GPIOs
  virtual void outputs(uint32_t set, uint32_t clear) = 0;
  virtual uint64_t ticks() = 0;             // the RTC timer
  virtual uint32_t low_power_state() = 0;   // RTC_CNTL_LOW_POWER_ST_REG
  virtual void wake_main() = 0;             // SW_CPU_INT was set
  virtual void timer_off() = 0;             // ULP_CP_SLP_TIMER_EN was cleared
  virtual void stored() {}                  // something in .bss was written
  /** Cycles for which inputs() can't change, and until ticks() reaches t: to skip waiting. */
  virtual uint64_t quiet_cycles() { return 0; }
  virtual uint64_t cycles_until(uint64_t /*tick*/) { return 0; }
};

// For suite_on_emu.cpp, in suite_emu.cpp: one run of the program on `shared`.
extern const uint32_t ST_READY, ST_UP;  // RTC_CNTL_LOW_POWER_ST_REG
void emu_load(const char *elf);
void emu_run(Bus &bus, void *shared, uint32_t shared_size, uint32_t sck, uint32_t timeout_ticks);
uint32_t emu_stack_used();

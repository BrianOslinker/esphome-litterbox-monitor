// The emulator for suite_on_emu.cpp: apart from it, as this needs ESP-IDF's real headers.
#include "ulp_emu.h"

const uint32_t ST_READY = RTC_CNTL_RDY_FOR_WAKEUP, ST_UP = RTC_CNTL_MAIN_STATE_IN_IDLE;
static Emu *g_emu;

void emu_load(const char *elf) { g_emu = new Emu(elf); }

void emu_run(Bus &bus, void *shared, uint32_t size, uint32_t sck, uint32_t timeout_ticks) {
  Emu &e = *g_emu;
  uint8_t *at = e.mem + e.sym("battery_ulp");
  if (e.sym("battery_ulp") + size > e.bss_end()) throw Fault("battery_ulp has another size");
  memcpy(at, shared, size);
  memcpy(e.mem + e.sym("battery_ulp_sck"), &sck, 4);
  e.bus = &bus;
  e.timeout_ticks = timeout_ticks;
  try {
    e.run();
  } catch (Stopped &) {
    memcpy(shared, at, size);
    throw;
  }
  memcpy(shared, at, size);
}
uint32_t emu_stack_used() { return Emu::MEM - g_emu->low_sp; }

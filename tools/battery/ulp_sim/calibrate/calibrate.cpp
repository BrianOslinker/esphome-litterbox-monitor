// How many cycles does an access take? Espressif tuned the NOPs and the overhead
// in ulp_riscv_delay_us() on real chips (ulp_riscv_utils.c, "calibrated for this
// target"). The emulator runs that function: the row in which each delay comes
// out as long as it says is the likely speed of the real one.
#include "../ulp_emu.h"

struct Nothing : Bus {
  void spend(uint64_t) override {}
  uint32_t inputs() override { return 0; }
  void outputs(uint32_t, uint32_t) override {}
  uint64_t ticks() override { return 0; }
  uint32_t low_power_state() override { return 0; }
  void wake_main() override {}
  void timer_off() override {}
};

int main(int argc, char **argv) {
  if (argc < 2) return 2;
  uint32_t us[12] = {2, 3, 4, 5, 6, 8, 10, 15, 20, 30, 50, 100}, got[12];
  printf("asked for, us:     ");
  for (uint32_t u : us) printf("%7u", u);
  for (uint32_t wait = 0; wait <= 4; wait++) {
    Emu e(argv[1]);
    Nothing b;
    e.bus = &b, e.wait = wait;
    uint8_t *at = e.mem + e.sym("battery_ulp");
    memcpy(at, us, sizeof us);
    e.run();
    memcpy(got, at, sizeof got);
    printf("\n+%u cycles an access:", wait);
    for (uint32_t c : got) printf("%7.2f", c / CYCLES_PER_US);
  }
  printf("\n");
}

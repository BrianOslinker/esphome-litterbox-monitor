# box2_power.h on the Mac

Runs the wake-check logic (baseline, cold-offset learning, drift, confirm read,
heartbeat, missing HX711) against a fake HX711, with ESP-IDF stubbed out in
`stub/`. No hardware needed; it does not measure anything real.

Also covers `box2_ota_logic.h`: the verdict on a new firmware, and the flash
record both images read. The component that acts on them isn't run here.

```bash
c++ -std=c++17 -Wall -Wno-unused-variable -Itools/box2/host_test/stub -I. tools/box2/host_test/test.cpp -o /tmp/box2_test && /tmp/box2_test
```
Ends with `ALL OK`.

## The ULP version

`ulp_test.cpp` covers the idle check on the ULP (`box2_ulp_logic.h`, the same
file the ULP runs, and `box2_ulp.h`) with the pins, HX711s and clocks of
`ulp_sim.h`. It plays random sequences to the ULP's integer check and to the main
CPU's float check and compares every decision, then goes through whole sleeps:
cut off at any moment, lost wakes, a crashed or silent ULP, faults, heartbeat,
trace, probation. The register code in `ulp/box2_ulp.c` isn't run here. Takes
about a minute.

```bash
c++ -std=c++17 -O2 -Wall -Wno-unused-variable -DCONFIG_ULP_COPROC_TYPE_RISCV=1 -Itools/box2/host_test/stub -I. tools/box2/host_test/ulp_test.cpp -o /tmp/box2_ulp_test && /tmp/box2_ulp_test
```
Ends with `ALL OK`.

# battery_power.h on the Mac

Runs the wake-check logic (baseline, cold-offset learning, drift, confirm read,
heartbeat, missing HX711) against a fake HX711, with ESP-IDF stubbed out in
`stub/`. No hardware needed; it does not measure anything real.

Also covers `battery_ota_logic.h`: the verdict on a new firmware, and the flash
record both images read. The component that acts on them isn't run here.

```bash
c++ -std=c++17 -Wall -Wno-unused-variable -Itools/battery/host_test/stub -I. tools/battery/host_test/test.cpp -o /tmp/battery_test && /tmp/battery_test
```
Ends with `ALL OK`.

`event_test.cpp` covers the first event of a wake: a box that comes back after a
long time off the scale, a brief bump, a cat that was there from the start. It
uses the real box tracker (`state_analyzer.h`). `watchdog_test.cpp` covers the
watchdog that guards the sleeps of a new firmware, against a model of its
registers and of what ESP-IDF 6.1.1 does before sleeping. That the chip does the
same needs a bench test. `remote_test.cpp` covers what the app may ask of the
box while it sleeps (`battery_remote.h`). `record_test.cpp` covers the calibration and
firmware at the end of a recording. `chip_temp_test.cpp` checks that reading the chip's
temperature leaves its sensor without power, against a model of ESP-IDF 6.1.1's driver.

```bash
for t in event_test watchdog_test remote_test record_test chip_temp_test; do c++ -std=c++17 -Wall -Itools/battery/host_test/stub -I. tools/battery/host_test/$t.cpp -o /tmp/$t && /tmp/$t; done
```
Each ends with `ALL OK`.

## The ULP version

`ulp_test.cpp` covers the idle check on the ULP (`battery_ulp_logic.h`, the same
file the ULP runs, and `battery_ulp.h`) with the pins, HX711s and clocks of
`ulp_sim.h`. It plays random sequences to the ULP's integer check and to the main
CPU's float check and compares every decision, then goes through whole sleeps:
cut off at any moment, lost wakes, a crashed or silent ULP, faults, heartbeat,
trace, probation. The register code in `ulp/battery_ulp.c` isn't run here. Takes
about a minute.

```bash
c++ -std=c++17 -O2 -Wall -Wno-unused-variable -DCONFIG_ULP_COPROC_TYPE_RISCV=1 -Itools/battery/host_test/stub -I. tools/battery/host_test/ulp_test.cpp -o /tmp/battery_ulp_test && /tmp/battery_ulp_test
```
Ends with `ALL OK`.

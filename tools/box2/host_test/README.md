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

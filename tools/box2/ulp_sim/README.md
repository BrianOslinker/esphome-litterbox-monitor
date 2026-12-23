# The compiled ULP program on the Mac

Runs `ulp_main.elf`, the compiled `ulp/box2_ulp.c`, one RISC-V instruction at a time: its registers, stack and
timing, which `../host_test/ulp_test.cpp` can't see. No hardware needed; it proves nothing about real pins,
sleep current or status bits.

```bash
tools/box2/ulp_sim/run.sh /Users/oz/smart-litterbox/builds/battery-ulp-29d1fb9/ulp_main.elf
```
One to two minutes; ends with `EVERYTHING OK`. Lines with `FINDING` are faults of the firmware that it shows on purpose.
Needs ESP-IDF 6.1.1 and the RISC-V compiler that ESPHome installed.

| File | |
|---|---|
| `ulp_emu.h` | The processor, RTC memory and registers. Anything it doesn't model stops the run |
| `hx711.h` | Four HX711s from the datasheet, on one PD_SCK |
| `sim_test.cpp` | The scenarios, each run beside the same C code compiled for the Mac |
| `suite_on_emu.cpp`, `suite_emu.cpp` | `ulp_test.cpp` unchanged, with the compiled program in place of the C code; `findings` shows the faults with the main processor's real code |
| `build_ulp.sh`, `mutants.py` | Builds the program from source (byte for byte the same), then 18 broken versions that must be caught |
| `calibrate/` | Which speed fits the delays Espressif tuned on real chips |

Sources are cited at the top of `ulp_emu.h` and `hx711.h`.

Assumed, as no document says:
- Memory and registers answer in one cycle. `calibrate` suggests one or two cycles more; `speed` tries up to 64 more.
- `RTC_CNTL_TIME_UPDATE` copies the timer at once (`wraps` also tries a tick late).
- The status bits are as in Espressif's older-ULP examples (`wrong_status` tries the others).
- A conversion that ends during a read shows as DOUT low after the 25th pulse.
- A stop by the main processor takes effect between two instructions.

One count is not compared: late readings while all four DOUTs are stuck low, which depends only on speed.

Waiting for a conversion is jumped over in whole turns of the loop; `no_skip` plays every instruction and gets the
same memory and time.

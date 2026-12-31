# Scenarios

Plays a day on the scale through `components/litterbox` on the Mac, in seconds, and checks what comes out:
totals, visit records, calibration, setups and restarts.

    ARDUINOJSON=<its src folder> sh tools/host_sim/run.sh [NAME...]

`NAME` is a class or a test of `test_sim.py`, such as `Calibration.test_second_keeps_the_level`.

## A scenario

One step per line, played after each other.

| Line                 | What                                                              |
| -------------------- | ----------------------------------------------------------------- |
| `20 4000`            | 20 s with 4000 g on the scale, 0.5 g noise                        |
| `15 9460 60`         | The same with 60 g noise, a cat that digs                         |
| `5 silent`           | No readings for 5 s                                               |
| `5 stuck`            | The last reading, over and over                                   |
| `press <button>`     | Presses it at this moment                                         |
| `order <what> <JSON>`| A command, by the names in `box_sim.cpp`                          |
| `clock <day>`        | The clock gets set, to this day of the year (360 at the start)    |

A level without any noise looks like a dead scale, so keep some.

## The box at the start

`Run(scenario, reset=, end=, prefs=, SIM_...=)`. The first run finds in flash what the YAML globals of earlier
versions kept there: 4000 g tare, 3 visits, 90 g waste, 2 kg litter. `prefs` goes on with the flash of a run before.

| Variable                                           | What                                              |
| -------------------------------------------------- | ------------------------------------------------- |
| `SIM_TARE_G`, `SIM_COEF`, `SIM_CALTARE`            | The tare, and the calibration in counts           |
| `SIM_CAL_AT`, `SIM_DRIFT`                          | When it was calibrated, and the drift since       |
| `SIM_NO_CLOCK`                                     | The clock isn't set                               |
| `reset`                                            | How it started: `software` or `power`             |
| `end`                                              | `restart`, or `power`: pulled without a warning   |

`states` has the box each time something about it changed, `records` the visits as sent, `held` how many still wait.

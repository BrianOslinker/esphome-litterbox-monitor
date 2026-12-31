# My mains box on your component

The firmware of my mains box, moved from its one big YAML onto `components/litterbox`.
Take from it what you like, or carry on from here.

**State, 31 December 2026: built and tested on my computer, not installed. No real box has run it.**
Written with Claude's help.

## At a glance

| What | Where |
| --- | --- |
| What it stands on | Your `modularity` (`ddb3e6b`) with my pull requests 15 to 20 |
| The box's YAML | [`litterbox-mains.yaml`](../litterbox-mains.yaml): cats, pins and time zone are mine |
| What I added | [Below](#what-i-added) |
| How it was tested | [Below](#tested-and-not-tested) |
| What it does differently from my box today | [Below](#differences-from-my-box-today) |
| The firmware on my box today | [`share/mains`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/share/mains), without a fix of 31 December |

## What I added

Your component does the rest: tracking, scoops, refills, daily counts, the wobble warning and the visit store.

| Piece | Where | Notes |
| --- | --- | --- |
| My visit analysis | `components/litterbox/state_analyzer.h` | Replaces yours, so that my verdicts stay the same. Has the lid and its own filter for wrong readings, which differs in timing from PR 18 |
| Lid, digging, partly seen visits, a silent scale | `litterbox.cpp`, `scale_watch.h` | The lid is off by default |
| Taking back a false refill | `undo.h` | |
| Automatic empty box and full litter weights | `litterbox.cpp` | Off by default |
| Two fixes to the daily counts | `litterbox.cpp`, commits `a289e2b` and `e9902bd` | Visits from before the clock was set stay when the day changes. A split visit counts when only its second half recognised the cat |
| Held visits | `visit_time.h`, `visit_store.h` | A visit waits up to 24 h for the clock |
| Confirmed visits | `mqtt_confirm.h` | QoS 1, delivered once the broker has it. Nothing else may use QoS 1 then |
| My extra `stats` and settings | `components/litterbox_mqtt/`, [MQTT.md](MQTT.md) | |
| A guided calibration page, `/setup` | `components/setup_page/`, `components/scale_source/` | |
| A status page, `/` | `components/box_page/` | |
| My partition table | `partitions.csv` | Keeps `nvs` in its place, so the calibration and settings survive |

One cat's pees are short and not very still, so `duration_rule_cat` judges that cat by length alone.
The comments name `docs/TUNING-NOTES.md`: it is on
[`share/mains`](https://github.com/BrianOslinker/esphome-litterbox-monitor/blob/share/mains/docs/TUNING-NOTES.md).

## Tested, and not tested

| Check | Result |
| --- | --- |
| 1,364 recorded visits | The same verdicts as my box's firmware today |
| 174 scenarios (`tools/host_sim`) | Pass, with the differences below |
| Unit tests (`tools/*/run.sh`) | Pass |
| Size | 1,129,250 bytes of flash, 121,727 of RAM set aside at build. 33 KB and 4 KB less than my firmware today |

**Not tested:** a real box, a real broker with this version, the pages against a real box, and updating from my firmware of today or going back.

The tests need `ARDUINOJSON` set to the `src` folder of ArduinoJson.

## Differences from my box today

| What | Today | Here |
| --- | --- | --- |
| Over 20 g lighter after a power cut | Totals 0 | Totals unknown |
| Over 20 g lighter after a restart or update | Totals stay | Totals unknown |
| Known weight for calibrating | From 500 g | From 1,000 g |
| Full litter weight with an empty box | Stored | Refused under 0.05 kg |

## Before it can go on my box

- My Pet Assistant has to understand the new messages. It refuses the new `stats` today.
- The broker has to allow the new topics.
- Updates through the app aren't in this branch yet.

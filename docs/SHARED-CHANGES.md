# My changes to the litterbox monitor

Two versions, for you to read or take from:

| Branch | What it is | State |
| --- | --- | --- |
| [`share/mains`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/share/mains) | Your ESP32 monitor with fixes, a lid and a scale check | Runs on my mains box, updated 26 December 2026 |
| [`share/battery`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/share/battery) | A second box: XIAO ESP32-S3, four HX711s, deep sleep | An experiment. **It has not passed its bench test** |

Written with Claude's help and tried on one box, one lid and two cats. My own settings are in `litterbox-monitor.yaml`
and, on `share/battery`, `litterbox-battery.yaml`: cats, pins, time zone. Leave those out.

## Already in pull requests

8 (box tracking), 9 (buttons for the empty box and full litter weights) and 10 (lid weight). On 25 December 2026, 9 and 10 each
got one later fix from this branch:

- 9: the buttons sit under Controls, like Calibrate Scale.
- 10: a 1 kg press counts as the lid going on. A gentle press after a refill was missed at 1.5 kg.

## Easy to take

Each of these is a branch with one commit on your `main` (`e2190b6`). They merge without conflicts, in any order, also with
8, 9 and 10. Each compiles on your version, but I have only run them on my box as part of `share/mains`.

| Branch | What goes wrong without it |
| --- | --- |
| [`fix/pre-entry-baseline`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/fix/pre-entry-baseline) | Something put on the box after the event starts, like the lid after a scoop, is counted as part of the cat |
| [`fix/merge-1s-fragment`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/fix/merge-1s-fragment) | A still stretch of exactly 1 s after a short twitch isn't joined back on, so its time doesn't count |
| [`fix/same-type-periods`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/fix/same-type-periods) | Two still periods of the same type are reported as unknown instead of that type |

I replayed recorded visits through the first two, on my build. Each changed the result of only the visit it was written for.
For the second, that visit's stretches add up to 5.2 s: enough on my build, but still under your 8 s minimum.

## Worth reading, but tied to the rest

These conflict with your `main`, so use them as descriptions of a problem and one answer to it.

| Commit | What it does |
| --- | --- |
| `83ee928` | Drops a single garbled HX711 reading before judging stillness. A median of three was worse: it smooths the cat's wobble too |
| `d069f4d` | Weighs a cat by her average in the box instead of her steadiest moment. Visit-to-visit scatter fell from 59 to 33 g and from 45 to 36 g |
| `7391297` | Judges one cat by how long she holds still, because she wobbles when she pees |
| `faa772d` | Weighs a cat correctly right after a refill |
| `508f89e` | Takes back a "refill" when the same weight comes off again |
| `b2c8d52` | Reports a scale that has gone silent, and doesn't guess what happened while the power was off |
| `1021bc4` | Keeps a visit in the journal until the broker confirms it, among other fixes |

The last four are new, and mostly tested on a computer so far. So is counting a small scoop by the digging: 20 s of work with the lid off
counts from 5 g lighter instead of 20 g. It still misses a scoop when the level wanders by as much as was taken out.

Why the numbers are what they are, with the measurements behind them: [TUNING-NOTES.md](TUNING-NOTES.md).

`b2c8d52` can't see every bad connection. My mains box has one now that reads low without going quiet, and no warning comes on.

`tools/host_sim` runs the real YAML on a computer with a pretend scale, so a scoop, a refill or a power cut can be tested in
seconds. See its [README](../tools/host_sim/README.md).

## The battery box

It checks the scale every couple of seconds while asleep and starts fully only when the weight changes. It then runs the same visit
logic as the mains box, sends the record over MQTT and goes back to sleep.

- `battery_power.h`: the check, the sleep and the slow drift of a cold scale.
- `battery_ulp_logic.h`, `battery_ulp.h`, `ulp/`: the same check on the chip's small low-power processor.
- `battery_remote.h`: settings and missed cleans sent from Pet Assistant. They wait at the broker until the box wakes, and each is carried
  out once.
- `components/quad_hx711`: one HX711 for each load cell, so a dead or loose cell can be named.
- `components/battery_ota`: updates fetched from Pet Assistant, tried first and undone if they fail.
- `components/cal_page`: a guided calibration page served by the box.
- `tools/battery`: the generator for `litterbox-battery.yaml`, and tests that need no hardware.

The measurements behind its numbers: [BATTERY-TUNING-NOTES.md](https://github.com/BrianOslinker/esphome-litterbox-monitor/blob/share/battery/docs/BATTERY-TUNING-NOTES.md).

Known problems:

- The level sinks by 20 to 40 g while it sleeps, and I don't know why yet. Since 26 December 2026 it no longer learns that as the cells' cold
  offset, which had made the starting level after a visit up to 30 g too high. Once that was recorded as a scoop with nobody there, so
  don't trust its waste weights or its scoops.
- Undoing a bad update has never been tried on the real box.
- Settings from the app are installed on it since 25 December 2026, but none has been sent to it yet.
- It does nothing special when the battery runs low.
- Battery life isn't measured yet.

## The app

My version of Pet Assistant, with screenshots and a demo:
[what I changed and why](https://github.com/BrianOslinker/cat-health/blob/showcase/docs/showcase/README.md).

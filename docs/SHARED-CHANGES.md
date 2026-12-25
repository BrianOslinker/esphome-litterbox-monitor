# My changes to the litterbox monitor

Two versions, for you to read or take from:

| Branch | What it is | State |
| --- | --- | --- |
| [`share/mains`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/share/mains) | Your ESP32 monitor with fixes, a lid and a scale check | Runs on my mains box, updated 24 December 2026 |
| [`share/battery`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/share/battery) | A second box: XIAO ESP32-S3, four HX711s, deep sleep | An experiment. **It has not passed its bench test** |

**You're welcome to use any of my changes here, however you like.** No credit needed.

Written with Claude's help and tried on one box, one lid and two cats. My own settings are in `litterbox-monitor.yaml`
and, on `share/battery`, `litterbox-2.yaml`: cats, pins, time zone. Leave those out.

## Already in pull requests

8 (box tracking), 9 (buttons for the empty box and full litter weights) and 10 (lid weight). This branch has two later fixes
that are not in them yet:

- `7fd8843`, for 10: a 1 kg press counts as the lid going on. A gentle press after a refill was missed at 1.5 kg.
- `93c99e6`, for 9: the buttons sit under Controls, like Calibrate Scale.

## Easy to take

These three apply to your `main` (`e2190b6`), in this order, with no conflicts:

| Commit | What goes wrong without it |
| --- | --- |
| `81d9959` | Something put on the box after the event starts, like the lid after a scoop, is counted as part of the cat |
| `137a324` | A short twitch splits one squat, and a still stretch of exactly 1 s isn't joined back on |
| `2e8f64d` | Two still periods of the same type are reported as unknown instead of that type |

I replayed recorded visits through the first two. Each changed the result of only the visit it was written for.

## Worth reading, but tied to the rest

These conflict with your `main`, so use them as descriptions of a problem and one answer to it.

| Commit | What it does |
| --- | --- |
| `3fc30f9` | Drops a single garbled HX711 reading before judging stillness. A median of three was worse: it smooths the cat's wobble too |
| `cb83f68` | Weighs a cat by her average in the box instead of her steadiest moment. Visit-to-visit scatter fell from 59 to 33 g and from 45 to 36 g |
| `9e6aa31` | Judges one cat by how long she holds still, because she wobbles when she pees |
| `945f037` | Weighs a cat correctly right after a refill |
| `494b51b` | Takes back a "refill" when the same weight comes off again |
| `eef8841` | Reports a scale that has gone silent, and doesn't guess what happened while the power was off |
| `ec222b4` | Keeps a visit in the journal until the broker confirms it, among other fixes |

The last four are new, and mostly tested on a computer so far.

`eef8841` can't see every bad connection. My mains box has one now that reads low without going quiet, and no warning comes on.

`tools/host_sim` runs the real YAML on a computer with a pretend scale, so a scoop, a refill or a power cut can be tested in
seconds. See its [README](../tools/host_sim/README.md).

## The battery box

It checks the scale every couple of seconds while asleep and starts fully only when the weight changes. It then runs the same visit
logic as the mains box, sends the record over MQTT and goes back to sleep.

- `box2_power.h`: the check, the sleep and the slow drift of a cold scale.
- `box2_ulp_logic.h`, `box2_ulp.h`, `ulp/`: the same check on the chip's small low-power processor.
- `box2_remote.h`: settings and missed cleans sent from Pet Assistant. They wait at the broker until the box wakes, and each is carried
  out once.
- `state_analyzer.h` on that branch also counts a scoop by the digging: 20 s with the lid off, and at least 5 g lighter.
- `components/quad_hx711`: one HX711 for each load cell, so a dead or loose cell can be named.
- `components/box2_ota`: updates fetched from Pet Assistant, tried first and undone if they fail.
- `components/cal_page`: a guided calibration page served by the box.
- `tools/box2`: the generator for `litterbox-2.yaml`, and tests that need no hardware.

Known problems:

- The level sinks by 20 to 40 g while it sleeps, and I don't know why yet. Once that was recorded as a scoop with nobody there, so
  don't trust its waste weights or its scoops.
- Undoing a bad update has never been tried on the real box.
- Settings from the app are installed on it since 25 December 2026, but none has been sent to it yet.
- It does nothing special when the battery runs low.
- Battery life isn't measured yet.

## The app

My version of Pet Assistant, with screenshots and a demo:
[what I changed and why](https://github.com/BrianOslinker/cat-health/blob/showcase/docs/showcase/README.md).

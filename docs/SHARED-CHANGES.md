# My changes to the litterbox monitor

Two versions, for you to read or take from:

| Branch | What it is | State |
| --- | --- | --- |
| [`share/mains`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/share/mains) | Your ESP32 monitor with fixes, a lid and a scale check | Runs on my mains box since 31 December 2026 (my build `6cab34e`), with your `main` up to `ea34d52` merged in |
| [`share/battery`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/share/battery) | A second box: XIAO ESP32-S3, four HX711s, deep sleep | An experiment. My battery box has run my build `82fab03` since 31 December 2026; the sensor fix on top (`29da99c`) was sent to it on 1 January 2027. **It has not passed its bench test** |

Written with Claude's help and tried on one box, one lid and two cats. My own settings are in `litterbox-monitor.yaml`
and, on `share/battery`, `litterbox-battery.yaml`: cats, pins, time zone. Leave those out.

## Already in pull requests

8 (box tracking), 9 (buttons for the empty box and full litter weights) and 10 (lid weight). On 25 December 2026, 9 and 10 each
got one later fix from this branch:

- 9: the buttons sit under Controls, like Calibrate Scale.
- 10: a 1 kg press counts as the lid going on. A gentle press after a refill was missed at 1.5 kg.

## Easy to take

Each of these is a branch with one commit. On 29 December 2026 they merged into your `main` (`c89dd09`) without conflicts, one by one and
all together with 8, 9 and 10. All of them together compile on your version. They have only run on my box as part of
`share/mains`, the last one since 29 December.

| Branch | What goes wrong without it |
| --- | --- |
| [`fix/pre-entry-baseline-2`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/fix/pre-entry-baseline-2) | Something put on the box after the event starts, like the lid after a scoop, is counted as part of the cat. Replaces `fix/pre-entry-baseline`, which conflicts with your `43df2b1` |
| [`fix/same-type-periods`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/fix/same-type-periods) | Two still periods of the same type are reported as unknown instead of that type |
| [`fix/merge-1s-fragment`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/fix/merge-1s-fragment) | A still stretch of exactly 1 s after a short twitch isn't joined back on, so its time doesn't count |
| [`fix/journal-unmapped`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/fix/journal-unmapped) | If the journal partition is found but can't be mapped, `step()` divides by zero and the box keeps restarting. Found by reading the code |

I replayed 1,350 recordings from my boxes, 213 of them with a cat, through your analyzer with and without the first three:

- `fix/pre-entry-baseline-2` changes one cat visit: 5.79 kg and 24 g left, instead of 6.24 kg and 475 g. Without a cat, some waste
  figures and period counts change.
- `fix/same-type-periods` turns 5 unknown visits into two pees and three poops.
- `fix/merge-1s-fragment` changes none. It mattered on my build, where a shorter still time counts than your 8 s.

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

The last four are from late December, and mostly tested on a computer so far. So is counting a small scoop by the digging: 20 s of work with the lid off
counts from 5 g lighter instead of 20 g. It still misses a scoop when the level wanders by as much as was taken out.

### New on 29 December 2026

These came in as one commit on `share/mains`, on top of your `ea34d52`. The host tests, the simulated box and a test against a real
Mosquitto with a pretend box pass. Since then my mains box has recorded a few real visits this way, and carried out one change of settings.

| Where | What it does |
| --- | --- |
| `visit_time.h`, `visit_store.h` | A visit that ends before the box knows the time waits in the journal, for a day at most, and is then dated. The time comes from the internet too, not only from Home Assistant |
| `box_messages.h` | Sends the box's readings and warnings over MQTT as `stats` and `live`, for Pet Assistant. The native API works as before |
| `box_orders.h` | Takes settings and missed cleans from the app over MQTT. Each is carried out once, after an open visit has ended |
| `components/box_page` | The box's own page: what is wrong, if anything. It works without the broker. ESPHome's page is behind "Advanced", with every row under a heading |
| `state_analyzer.h` | A weight more than 8 % off a cat's own isn't stored: a cat half out of the box was stored too light, and its next visit matched no cat |
| `state_analyzer.h` | A cat that gets in right after the box was put back is counted. It was filed as the box being lifted |
| `scale_watch.h` | A blocked main loop is no longer taken for a silent scale |

### New on 30 December 2026

On the boxes for hours, not weeks. The host tests and the simulated box pass.

| Where | What it does | State |
| --- | --- | --- |
| `components/scale_source` | Averages a few seconds of raw counts and gives their noise. One HX711 so far, with room for four cells | `share/mains`. Only tested on a computer |
| `components/setup_page`, `box_setup.h` | A guided calibration at `/setup`, a corner check, and the first box, lid and cat weights. Visits wait while it is open | `share/mains`. The page opens on my box, but I haven't calibrated a real scale with it yet |
| `visit_store.h` | A visit that can't be sent no longer holds back the later ones | Both. Not seen on a box yet |
| `visit_blob.h` | Each visit says how the scale was calibrated and which build ran | Both. Seen in one real visit on the mains box |
| `box_messages.h` | More readings: `measured_box_g`, `litter_added_g`, `tared_g`, `chip_temp_c` | `share/mains`, running. The battery box sends only `chip_temp_c` of these |
| `litterbox-monitor.yaml` | Empty Box Weight and Full Litter Weight no longer change by themselves, unless two new switches are on | `share/mains`, running |
| The lid | A lid put back while the box is away no longer stays marked as off. On the battery box, lifting the box off with its lid off no longer counts as a scoop | Both. Not seen on a box yet |
| `visit_time.h`, `wobble_meter.h`, `state_analyzer.h` | The battery version now has the held visits, your warning for an unsteady scale and the fixes of 29 December | `share/battery`. New, hardly tested on the box |

### New on 1 January 2027

The host tests and the simulated box pass.

| Where | What it does | State |
| --- | --- | --- |
| `chip_temp.h` | Reads the chip's temperature once, then switches the sensor off | `share/battery`. Sent to my box on 1 January. Whether it saves battery isn't measured yet |
| `battery_remote.h`, `litterbox-battery.yaml` | The two switches for the automatic weights, as on the mains box, set from the app | `share/battery`, running since 31 December |
| `litterbox-monitor.yaml`, `litterbox-battery.yaml` | An automatic raise of Full Litter Weight is taken back for a day, if what raised it comes off again | Both. Running on the mains box since 31 December. Not seen in use on either box |

**If you read the chip's temperature on a box that sleeps:** ESPHome's `internal_temperature` switches the sensor on at start and never off.
Deep sleep normally cuts its power, but a box that keeps the `RTC_PERIPH` power domain on, as mine does for the ULP, keeps the sensor powered too. I
found this by reading the code. My battery has dropped faster since I added the reading, but I can't say yet that the sensor is why. A box that never
sleeps isn't affected.

I plan to move all this onto your `modularity` branch: [notes and questions](https://github.com/BrianOslinker/esphome-litterbox-monitor/blob/notes/modularity/docs/MODULARITY-NOTES.md).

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

- The level sinks after a cat has been in, and lately also with nobody there. I don't know why yet. Since 26 December 2026 it no longer learns that as the cells' cold
  offset, which had made the starting level after a visit up to 30 g too high. Once that was recorded as a scoop with nobody there, so
  don't trust its waste weights or its scoops: they read too heavy.
- Undoing a bad update has never been tried on the real box.
- Settings from the app are installed on it since 25 December 2026, but none has been sent to it yet.
- It does nothing special when the battery runs low.
- Battery life isn't measured yet. A drain test is running, and the charge has dropped about twice as fast since 31 December 2026. See
  "New on 1 January 2027".

## The app

My version of Pet Assistant, with screenshots and a demo:
[what I changed and why](https://github.com/BrianOslinker/cat-health/blob/showcase/docs/showcase/README.md).

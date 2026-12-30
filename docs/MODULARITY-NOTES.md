# Moving to `modularity`: findings, offers and questions

I read `modularity` and the MQTT draft at `272b9df`, and plan to move both my
boxes onto `components/litterbox`. The small packages, adding cats without
flashing, commands that empty themselves and the new flash layout all suit my
boxes well.

This is what I noticed, what I could send you and what I'd like to ask. I only
read the code, I haven't built it yet.

## Where everything is

| What | Where |
| --- | --- |
| What I'd take and keep, and why | [My plan](MODULARITY-PLAN.md) |
| Mains firmware | [`share/mains`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/share/mains), [what I changed](https://github.com/BrianOslinker/esphome-litterbox-monitor/blob/share/mains/docs/SHARED-CHANGES.md) |
| Battery firmware | [`share/battery`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/share/battery) |
| My Pet Assistant | [`showcase`](https://github.com/BrianOslinker/cat-health/tree/showcase), [guide](https://github.com/BrianOslinker/cat-health/blob/showcase/docs/showcase/README.md), [demo](https://brianoslinker.github.io/cat-health/) |

## Pieces I could send

Each would be a pull request of its own. The first four are in the firmware my
mains box runs, but the averaging and the held visits are only tested on my
computer so far. The file names are suggestions.

| Piece                 | File                                                      | Lines | What it does                                                  |
| --------------------- | --------------------------------------------------------- | ----- | ------------------------------------------------------------- |
| Confirmed visits      | `components/litterbox_mqtt/mqtt_confirm.h`                | 49    | A visit counts as sent once the broker has it                 |
| Averaged calibration  | `components/scale_source/`, 3 small headers               | 150   | The mean of a few seconds and its noise. One chip now, room for four |
| Visits without a clock | `components/litterbox/visit_time.h`                      | 55    | Holds a visit until the clock is set. Also changes `visit_store.h` |
| Totals after a restart | In my YAML now, would become a header                    | -     | Brings waste, visits and litter back when that is safe        |
| One chip              | `packages/scale-hx711.yaml`                               | -     | The HX711, out of the board files                             |
| Updates               | `packages/ota.yaml`                                       | -     | `ota` and `captive_portal`, out of `wifi.yaml`                |

The last two aren't written yet. They would let a battery box or one with four
chips use your board and Wi-Fi packages as they are.

## What I noticed

### `litterbox.cpp`

- **Totals:** `Carried` is only written when the cats change, so an update or a crash loses waste, visits and litter.
- **Calibration:** it takes a single reading, and doesn't check that the result makes sense.

### `litterbox_mqtt.h`

- **Visits** go out at QoS 0. One can be marked as delivered and still get lost if the connection drops.

### `docs/MQTT.md`

- **`scoop`:** after a restart the box no longer knows when the last visit was, so it could accept an old one. Keeping that time in flash would fix it.
- **`result`** holds one answer. If a sleeping box takes two actions in one go, the app may only see the second.

## Questions

### The component

1. Do you want my lid tracking (PR 10) and the filter for single wrong readings in `state_analyzer.h`, or should I keep them in my fork?
2. Would you take four or five optional hooks for battery boxes, in the style of `set_visit_sink()`? They are a clock that runs through sleep, a step before each reading, "is it busy?", "save now", and one before a restart.

### The messages

3. Could `cats` and `actions` carry an optional `id`, repeated in `result`? Then an app knows which answer is its own, and nothing is done twice.
4. Could a scoop also carry `visits` and `waste_g`, both optional? That catches another scoop or a top-up in between.
5. Could `stats` list these as optional: `scale_problem`, `measured_box_g`, `wobble_g`, `chip_temp_c`, `uptime_s`, `reset_reason`? And `live`: `tared_g`?
6. Could the visit record have the calibration, the exact build, and whether the scale went silent?

### Later

7. Do you want a guided calibration page on the box itself, behind a password, as an optional package?
8. A `rename_cat` would fix a typo without losing the day's counts.

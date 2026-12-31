# Moving to `modularity`: where things are

For Cristian, 31 December 2026. I'm moving both my litter boxes onto your `components/litterbox`.
**The mains box's firmware is built on it, but not installed. No real box has run any of this yet.**
Pick up whatever you like. Written with Claude's help.

## Where everything is

| What | Where | State |
| --- | --- | --- |
| Pieces for your `modularity` | [Pull requests](#pull-requests) 15 to 20 | Open, 20 as a draft |
| My mains box on your component | [`share/mains-modularity`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/share/mains-modularity), [guide](https://github.com/BrianOslinker/esphome-litterbox-monitor/blob/share/mains-modularity/docs/MAINS-VERSION.md) | Built, not installed |
| What is mine, what is yours, what comes next | [My plan](MODULARITY-PLAN.md) | |
| Bringing my Pet Assistant closer to yours | [Draft](APP-PLAN.md) | A draft, nothing is built |
| My older mains firmware | [`share/mains`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/share/mains), [what I changed](https://github.com/BrianOslinker/esphome-litterbox-monitor/blob/share/mains/docs/SHARED-CHANGES.md) | My box runs this, plus a later fix |
| My battery firmware | [`share/battery`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/share/battery) | An experiment. The box runs a slightly newer build |
| My Pet Assistant | [`showcase`](https://github.com/BrianOslinker/cat-health/tree/showcase), [guide](https://github.com/BrianOslinker/cat-health/blob/showcase/docs/showcase/README.md), [demo](https://brianoslinker.github.io/cat-health/) | In use. Slightly behind what I run |

## Pull requests

| Pull request | What it does | Stands on |
| --- | --- | --- |
| [15](https://github.com/cristianchelu/esphome-litterbox-monitor/pull/15) | Keeps waste, visits and litter across restarts and deep sleep | `modularity` |
| [16](https://github.com/cristianchelu/esphome-litterbox-monitor/pull/16) | `is_busy()`, and a way to read the calibration | 15 |
| [17](https://github.com/cristianchelu/esphome-litterbox-monitor/pull/17) | Keeps the time of the last visit, for a scoop after a restart | 16 |
| [19](https://github.com/cristianchelu/esphome-litterbox-monitor/pull/19) | Calibration that averages and checks | 17 |
| [20](https://github.com/cristianchelu/esphome-litterbox-monitor/pull/20), a draft | `stats`, `live`, commands and `result` over MQTT | 19 |
| [18](https://github.com/cristianchelu/esphome-litterbox-monitor/pull/18) | Leaves single wrong readings out of the visit | `modularity`, on its own |

15, 16, 17, 19 and 20 build on each other, so each also shows the ones before it until those are merged.
They cover numbers 1 to 4 of your list before the merge.
All are tested on my computer and compile for both your boards. PR 20 was also tried against a real Mosquitto,
with the component running on my computer.

## If you want to carry on

These aren't started, or aren't pull requests yet. If you begin one, tell me, so that we don't both write it.

| Piece | Where it is now |
| --- | --- |
| Visits held until the clock is set | `visit_time.h` and `visit_store.h` in `share/mains-modularity` |
| Confirmed visits at QoS 1 | `mqtt_confirm.h`, same branch. The fallback to QoS 0 for records that don't fit in memory isn't written |
| `calibration`, `fw.build` and `silent` in the visit record | Same branch, with `scale_watch.h` for `silent` |
| Lid tracking, off by default | Same branch. Yours to take once `modularity` is in `main`, as agreed |
| A web page for a box that works alone | My `/setup` and status page are in `setup_page` and `box_page`, same branch. No visits, trends or updates yet |
| Trying it on a real box | Nobody has |

## Questions

1. Is the gap in the totals acceptable? If the box is scooped and used again during one power cut, its weight can look unchanged, and the old totals stay.
2. Are my two pages a useful start for yours, or would you rather begin fresh?
3. The app has [questions of its own](APP-PLAN.md#questions).

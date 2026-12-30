# My plan for `modularity`

How I'd move my two boxes onto your `components/litterbox`: what I'd take from
you, what I'd keep, and why. **Nothing is built, and none of it is settled.**
Your answers to the [questions](MODULARITY-NOTES.md#questions) can change it.

I compared `272b9df` with the firmware on my boxes on 30 December 2026, by
reading the code. My side is [`share/mains`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/share/mains)
and [`share/battery`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/share/battery).
Written with Claude's help.

## At a glance

| Topic | I'd use | In short |
| --- | --- | --- |
| Core | yours | `components/litterbox/` replaces my one big YAML |
| Packages | both | Yours, plus mine for the scale and the battery |
| Scale | both | Your 10 Hz sensor for visits, my `ScaleSource` for calibration |
| Battery | mine | With a few small hooks in your component |
| Cats | yours | Added and removed while running |
| Saved values | both | Your `Kept<T>`, my way of restoring totals |
| Partitions | mine for now | Moving would wipe the calibration and settings |
| MQTT component | both | Yours, plus confirmed visits |
| Commands | both | Your topics, plus an optional `id` |
| `stats`, `live` | both | Your cats by name, `still` and `calibration`, plus my diagnostics |
| Calibration | both | Your MQTT actions, plus `/setup` as an option |
| Home Assistant | yours | I'd need a way to turn discovery off, as Pet Assistant already announces my boxes |
| Scoop | both | Your `at`, plus my totals when they are known |
| Visit record | both | Your `config.cats`, plus my fields |
| **Visit analysis** | **open** | See below |

## Still open: the visit analysis

My `state_analyzer.h` has about 730 lines that yours doesn't, among them lid
tracking (PR 10) and a filter for single wrong readings. My boxes need both, so
with your version as it is they would judge visits differently.

If you want either one, I can send it. If not, I'd keep my own copy of that file
in my fork. Both are fine with me.

## The firmware

### Packages

- **As they are:** `native`, `mqtt`, `time-internet` and the boards.
- **New, from me:** `scale-single`, `scale-quad` and `power-battery`.
- **It would help** to have the HX711 out of the board files, and `ota` and
  `captive_portal` out of `wifi.yaml`.

### Scale

Your component reads one sensor, ten times a second. That stays, for visits.
Calibrating needs an average over a few seconds, a noise check and up to four
cells. [`ScaleSource`](https://github.com/BrianOslinker/esphome-litterbox-monitor/tree/share/mains/components/scale_source)
does that for one cell now. It could be passed in like your visit sink.

### Battery

Your component expects to be always awake. A few optional hooks, in the style of
`set_visit_sink()`, would be enough:

| Hook | Why |
| --- | --- |
| Clock | Time has to keep counting through deep sleep |
| Before a reading | Corrects warm-up drift and notices a silent cell |
| Is it busy? | No sleep during a visit or with records unsent |
| Save now | Saves before sleep |
| Before a restart | A change of cats mustn't restart the box in the middle of an update |

Sleep, the low-power check and updates stay in my own package.

### Totals after a restart

| What happened | Yours | Mine |
| --- | --- | --- |
| Restart after adding or removing a cat | kept | kept |
| Update or crash | unknown | kept |
| Power cut, weight unchanged | unknown | kept |
| Power cut, box lighter (scooped) | unknown | set to 0 |
| Power cut, box heavier | unknown | unknown |

### Partitions

Your component steps aside when the YAML names its own table, so nothing has to
change for me. I'd move to your layout when I next have to recalibrate anyway.

## The messages

- **Confirmed visits:** sent at QoS 1, and marked as delivered once the broker
  has them. Nothing else can use QoS 1 then, because ESPHome only remembers the
  last confirmed message.
- **`id`:** 8 hex characters, repeated in `result`. The box would remember the
  last few, so nothing is done twice.
- **Cats in `stats`:** Pet Assistant would accept both the old and the new form
  until both my boxes have moved.
- **Scoop:** `visits` and `waste_g` are optional. If they are sent and don't
  match, the box refuses. With unknown totals the app would send only `at`.
- **Calibration:** `/setup` and the MQTT actions mustn't run at the same time, so
  the actions would have to wait for the page.

## Order of work

1. Your answers, and a decision on the visit analysis.
2. Let the tests on both boxes finish, the first about 5 January.
3. Build it on a new branch: firmware first, then the messages. No other changes
   in behaviour.
4. Teach Pet Assistant both forms.
5. Replay every recorded visit and compare the verdicts, and check that all
   saved values survive.
6. Install it, the mains box first.

Anything you'd like to have comes as a small pull request of its own.

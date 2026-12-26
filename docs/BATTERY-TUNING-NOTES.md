# Battery box tuning notes

The recordings and tests behind the battery box's own numbers. What it shares with the
mains box is in `TUNING-NOTES.md`.

## Check interval

`check_interval_s`, 2 s. None of 163 recorded pees and poops was missed at any interval from
1 to 5 s. 5 s would use about half the power of 2 s (an estimate).

## Small scoops

`dig_time` (20 s) in the YAML, and `dig_s` and `DIG_MIN_G` in `state_analyzer.h`.

- This box's level sinks and creeps by up to 30 g, which can hide a clump: once, 33 g
  out read as 9 g. So long enough at work with the lid off counts as a scoop from a smaller loss.
- The quickest of 38 recorded scoops took 17 s. Those over 20 g don't need this rule.
- When someone only looked into the box, it came back level or a few grams up (twice, 32
  and 34 s of hands), which is why it has to end lighter.

## Warm-up

`warmup_share()` in `battery_power.h`. From the mains box's drift test, how much too
heavy it read after the HX711 powered up:

| Seconds | 0 | 5 | 20 | 45 | 60 |
|---|---|---|---|---|---|
| Grams | +14 | +6 | +3 | +0.7 | 0 |

The battery box's own curve is what Warm-up Trace is for.

## Cold offset: only from a quiet check-in

`learned_offset()` in `battery_power.h`. The checks read 4 to 7 g more than the warm box, and that
offset is taken off their average to get a visit's zero. At first it was learned in every sleep.

- After a visit the level still sinks, and that was learned as offset: -24.1 g after one
  pee. The next zero was then up to 30 g too high, and its waste that much too light.
- It fed itself: a check-in lasts 7 to 8 s, when `warmup_share()` is still 0.4, so 0.4 of the error
  went into the next warm level. Errors at successive check-ins: 29.6, 12.1, 5.3, 2.4 g.
- So it is learned only in the sleep after a check-in without a visit, and not if that check-in came
  within 3 minutes of falling asleep: a visit doesn't put the check-in off, so the level may still sink.
  The average of the checks follows the level in between.
- Until such a sleep has given an offset (after a power cut or an update that clears the sleep memory),
  every sleep may teach one.
- The zero follows the average up to 100 g from the last warm level (`DRIFT_MAX_G`). At 50 g, a sink of 52 g
  left the zero 52 g off, and the box would have judged a scoop. It sank about 46 g after that same pee.
- Left: a visit within 106 s of falling asleep is measured from the level the box went to sleep with,
  5 to 13 g too high in eight visits and 30 g in one. A wrong offset lasts until the next quiet check-in,
  and 0.4 of it remains after each.

## Litter weight that corrects itself

`corrected_litter()` in `battery_power.h`. Once 2 kg stood on the box was taken for litter,
which would have stayed wrong until the next scoop or top-up.

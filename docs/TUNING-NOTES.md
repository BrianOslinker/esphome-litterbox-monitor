# Tuning notes

Why the numbers and rules marked "Local" are what they are: the visits, recordings
and tests behind them. The code only says what must hold and points here.
How the features work: `POOPSENSE.md` and `BOX_TRACKING.md`.

## One cat judged by stillness

`set_duration_rule()` in `state_analyzer.h`, `duration_rule_*` in the YAML. Used for one cat;
the others keep the wobble rule.

- Her pees hold still for only 3-9 s, at a std dev of 3-7 g, so the wobble rule missed
  them or called them poops. Her poops held still for 14-20 s.
- Nothing left behind is no elimination, because lying or standing on the lid reads as
  long, very still stretches.
- With less than 10 g left a stretch needs 5 s (7 s for the other cats): one
  pee of hers held still for 6.1 s and left only about 1 g.

## Single bad readings

The glitch filter in `process_sample()`.

- One garbled HX711 reading below the 4 kg spike filter (-2 kg in one case; 1-3 a day)
  breaks a still stretch for a second, enough to cut a 5-8 s squat short.
- Tried and dropped: a plain median of three. It also smooths a cat's wobble, so the cat
  looks still for longer. It changed 6 of 181 replayed verdicts, and the thresholds were
  tuned on raw readings. The filter in use changes only true one-sample glitches.
- Replaying 1,393 recordings without the filter, what it replaced decided no verdict, and
  85 % of it was a cat's own movement. It stays: without it a garbled reading put at random
  into a real squat changed 1.5 % of one cat's verdicts and 0.4 % of the other's, and losing
  its 100 ms delay turned one real pee into nothing.
- The waste is the median of the last second for the same reason: a single
  -2010 g reading turned a pee into -184 g and "no elimination".

## Merging still stretches

`STABLE_MERGE_GAP` (3 s, upstream 1.5 s).

- One poop held still for 1-4 s at a time with 2-3 s jolts between,
  so no piece reached the 7 s minimum. Anything from 2.5 to 5 s changed no other
  journaled visit.
- Tried and dropped: ignoring stretches that wobble over 20 g. The gap once bridged a 5.8 s,
  158 g one into another visit and made it "unknown". Stretches of the same type now
  count as one, and replaying 1,393 recordings without the limit changed no verdict.

## Shortest elimination

The minimum in `post_process()`: 7 s, or 5 s if the cat left at least 10 g.

- Upstream's 8 s matches cat-health's StateAnalyzer, re-tuned on 1818 visits.
  At 5 s, a cat holding still for a few seconds while exploring read as an elimination.
- 7 s: one small pee held still for 7.0 s and was dropped at 8 s. Replaying
  the journal at 7 s changed no other visit.
- 5-7 s with weight left behind: one visit held still for 6.8 s and left 37 g.
  Exploring cats that hold still for about 5 s leave nothing, so they still read as
  no elimination.

## Weight averaged over the visit

`inbox_average()`, instead of the mean of the steadiest stretch.

- For one cat the steadiest stretch is the squat, which reads heavy, by 90 g in one visit.
  The four corner cells disagree by up to about 7 % (bottle tests), so any one posture is biased by where the cat stands. Averaging spreads that out.
- Over 56 visits it cut her visit-to-visit scatter from 72 to 48 g.
- Trimmed, because of front paws on the rim: in one visit, 14 s at 4-6 kg dragged a
  plain mean 265 g low.
- Mean and median too far apart means part of the weight was held off mid-visit,
  so no weight is given.
- It trims 1 s medians: the box has no room to sort all the samples.

## Visits that end too light

`low_end_weight` and `low_end_hold_s` in the YAML.

- One visit read over 1 kg low and was taken for the other cat, then the box sat 1.3 kg low
  for minutes and crept back. That recovery was counted as 1.3 kg of waste.
- Real visits end at most a few grams low. The worst of 68 journaled ones was -184 g, from
  one glitched reading.

## How still a cat gets

`PRE_LITTER_HOLD` (12 s) in `state_analyzer.h`, `top_up_settle_time` (30 s) in the YAML.

- Longest a cat held a 1 s spread under 2 g: 16.8 s, then 15.2, 15.1 and 13.0 s.
  Under 1.5 g, after the box tracker's median of three: 15.6 s.
- `PRE_LITTER_HOLD` stays at 12 s all the same: it stops counting once a cat is recognised.
  Tried 20 s: no recording changed, but with a made-up refill 13-20 s before 186
  real visits, no cat's weight came out right. At 12 s all did.

## Refills

`refill_undo_s` and `refill_undo_tolerance` in the YAML.

- Seen once: 2 kg stood on the box for a minute was counted as a refill.
- The biggest scoop on record took 236 g. The smallest refill (300 g) less the tolerance
  (50 g) stays above that, so a scoop after a small refill still counts.
- `raise_undo_s` (a day) covers an automatic raise of Full Litter Weight that the 2 h undo
  misses: a thing put down with a deep clean's refill, one of two things, or one left on
  longer. At least 300 g has to come off and leave at most 300 g over the old full weight. A
  day, as litter that was real only gets that low by scooping over many days.

## Small scoops

`dig_time` (20 s) in the YAML, and `dig_s` and `DIG_MIN_G` in `state_analyzer.h`.

- Seen once: one small poop came out, the box ended 15 g lighter and the 20 g limit
  missed it. So long enough at work with the lid off counts as a scoop from 5 g lighter.
- Replayed over 1,336 recordings, it changes only that one.
- The quickest of 38 recorded scoops took 17 s. Those over 20 g don't need this rule.
- When someone only looked into the box, it came back level or a few grams up (twice, 32
  and 34 s of hands), which is why it has to end lighter.

## Lid

The lid rules in `BoxMonitor`.

- **Left off from an earlier event**: with the lid wrongly taken for off, 8 s sags
  of 50-150 g were counted as scoops. So only a lid moved in this event waives the scoop's
  minimum duration.
- **Missed going back on**: counted as off for hours, with the box back at its
  level. With the lid off the box sits a lid's weight lower and nothing a cat does lifts it
  back, so a box at its old level has its lid on.
- **Level right after the lid went on**: the last closed plateau read 105 g
  low, being from before the last scoopful and the lid.
- **`LID_FIRST_SCOOP_G`, 400 g**: a first scoopful can be out before the box first holds
  still, and the biggest single scoop on record took 236 g. Once a 1092 g weight lifted
  off the lid read as lid off plus a scoop.
- **Via a level in between**: with a hand still on the box, the drop to lid off can
  be any amount.
- **`LID_PRESS_G`, 1000 g**: seating the lid pressed 1.9-8.3 kg in 17 of 17 recordings, but
  one gentle seating pressed only 1.2 kg and was missed. A cat landing overshoots
  its own weight by up to 1.3 kg (54 recorded).

## Partition table

`allow_partition_access` was on only for the one-off move to the journal table of upstream
PR 12. `partitions.csv` says why the table is written by hand.

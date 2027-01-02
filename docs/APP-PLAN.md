# Bringing my Pet Assistant closer to yours

**A rough draft, 31 December 2026, updated 2 January 2027. Apart from merging your `main`, nothing here is built or decided, and your answers will change it.**
Written with Claude's help.

**Aim:** a short, known list of differences, so that you can take what you like and I can keep merging your updates.
The apps don't have to be the same, and you don't have to want any of it.

## Where we stand

| What | How much |
| --- | --- |
| Your `main` in my app | Up to `785056bf` since 2 January 2027, with your 35 newest commits. I kept my own weight card and pee or poop rules, and left out one part ([4](#4-cats-no-weight-fits)). The public `showcase` is a little older: it has yours up to `cc5d279e`, without the 35 commits after it |
| My commits you don't have | About 300, nearly half of the added lines are tests |
| Your files I changed | About 240 |
| My database migrations | 7 |

What each difference does is in [DIFFERENCES.md](https://github.com/BrianOslinker/cat-health/blob/showcase/docs/showcase/DIFFERENCES.md).
It compares with `cc5d279e`. You can look around in the [demo](https://brianoslinker.github.io/cat-health/).

## At a glance

| # | Topic | My idea | In short |
| --- | --- | --- | --- |
| 1 | [Small fixes](#1-small-fixes) | offer now | Eight ready, one needs redoing |
| 2 | [Reading the trace](#2-reading-the-trace) | offer | Wrong readings, and what was on the box before the cat |
| 3 | [Pee or poop rules](#3-pee-or-poop-rules) | your call | Yours stay the default, mine become options |
| 4 | [Cats no weight fits](#4-cats-no-weight-fits) | yours, if it passes a test | Leave out refills and test weights first |
| 5 | Whose visit it was | yours | Already in use |
| 6 | [Cats' weights in the box](#6-cats-weights-in-the-box) | yours | It has to learn boxes over MQTT, then mine can go |
| 7 | [Boxes over MQTT](#7-boxes-over-mqtt) | both | Your messages and device controls, my box code |
| 8 | Messages while the app is off | offer | The broker keeps visits until the app is back, and old commands are never carried out late |
| 9 | Battery and firmware updates | offer later | After 7, and after the battery box's bench test. The firmware files aren't signed |
| 10 | Scale faults | offer | A record that never held a cat's weight isn't a visit. Many in an hour mean a bad connection |
| 11 | Pages | your call | Overview, weight card, litter box and device pages. Take what you like, the rest stays mine |
| 12 | [Health features](#12-health-features) | your call | Goal weight, pee comparison, food in grams |
| 13 | Home Assistant | yours | I'd drop my small additions |
| 14 | [Database](#14-database) | a rule | A migration you take keeps its file name |

## The topics

### 1. Small fixes

One commit each, on my fork. The first eight merge into your `main` at `785056bf` without conflicts, one by one and together.
I haven't run your tests on that combination.

| Branch | Prevents |
| --- | --- |
| [`fix/petlibro-feed-once`](https://github.com/BrianOslinker/cat-health/tree/fix/petlibro-feed-once) | A meal given twice |
| [`fix/media-lookup-rejection`](https://github.com/BrianOslinker/cat-health/tree/fix/media-lookup-rejection) | A failed lookup stopping the app |
| [`fix/restore-leftover-journal`](https://github.com/BrianOslinker/cat-health/tree/fix/restore-leftover-journal) | A restored backup mixed with the old database's journal |
| [`fix/petkit-stop-polling`](https://github.com/BrianOslinker/cat-health/tree/fix/petkit-stop-polling) | Polling after shutdown |
| [`fix/thingino-odd-hostname`](https://github.com/BrianOslinker/cat-health/tree/fix/thingino-odd-hostname) | Discovery crashing on an odd network name |
| [`fix/thingino-stay-disconnected`](https://github.com/BrianOslinker/cat-health/tree/fix/thingino-stay-disconnected) | A disconnected camera coming back |
| [`fix/today-past-midnight`](https://github.com/BrianOslinker/cat-health/tree/fix/today-past-midnight) | A page left open staying on yesterday |
| [`test/mock-device-macos`](https://github.com/BrianOslinker/cat-health/tree/test/mock-device-macos) | A test failing on macOS |
| [`fix/attach-without-https`](https://github.com/BrianOslinker/cat-health/tree/fix/attach-without-https) | Attaching a file doing nothing without https. **Conflicts** with your newer `EventAttachments.tsx`, so I'd redo it |

### 2. Reading the trace

My app skips a single wrong reading, and starts the cat's weight from what was on the box before it got in.

**To check first:** my filter works one reading late. In the firmware that delay turned two verdicts from poop to pee under your rules,
which is why pull request 18 there avoids it. I'd compare your verdicts with and without it before offering this.

Apart from that: two still periods of the same kind are "unknown" in your app. Mine counts them as one pee or poop, for a cat that shifted.

### 3. Pee or poop rules

You have one fixed rule. I have settings per box and a method per cat, and my defaults use your numbers: 4 g, 8 s and a 1.5 s gap.
It could come in layers, and you could stop after any of them:

1. The settings and where they are stored, with your rule as the only method
2. "Length" as a second method
3. The preview on past visits
4. "Length + time before", and the "Please check" marks

"Length + movement ratio" stays mine: it was fitted to one cat.

### 4. Cats no weight fits

Your `6884bd9e` scores such a visit by the weight in its own trace. I left it out for now. It changed 32 of my 1,393 recordings, nearly all to
a pee. Refills and test weights were among them, and none was a likely cat visit.

I'd try it again behind my check for scale movements (10). If only real cats are left, I'll use yours.

### 6. Cats' weights in the box

| | Your `RosterSync` | My `CatWeightSync` |
| --- | --- | --- |
| Which cat | A link set by a person | The same name |
| Weight sent | The latest | The middle of the last three visits |
| Sent when it differs by | 10 g | 3 % |
| Set by hand on the box | Overwritten | Kept until the cat's next visit |
| Boxes | Direct connection | Direct and MQTT |

I'd go with yours and give MQTT boxes your `RosterBinding`. Taking the middle of three visits would keep one odd reading out of the box.

### 7. Boxes over MQTT

Your app takes visit records over MQTT, beside a direct connection. Mine runs whole boxes on it.

- **Messages:** yours, from `docs/MQTT.md` in the firmware. My app doesn't understand them yet. It will take my old ones too, until both boxes have moved.
- **Settings and actions:** mine go around `composeControlSurface`. I'd like to move them onto it. It would have to wait for a sleeping box, for hours if needed.

### 12. Health features

Goal weight with fast and slow loss, pees against a cat's own usual, repeated squats, and food in grams. Each can come alone.
The limits were tried on two cats, and no vet has checked them.

Your newer commits add a target weight and a warning for sudden weight changes. I'm keeping my weight card for now. Your warning also catches
a sudden gain, which mine doesn't, so I may add it later.

### 14. Database

If you take a feature, please keep its migration's file name. Under another name it would run again on my database, where the table already exists.

## Order of work

1. Your answers.
2. The small fixes, one pull request each.
3. The trace reading (2), after its check.
4. The boxes on your messages and controls (6 and 7), before the first box gets its new firmware.
5. Whatever you want from the rest, one topic at a time. When you merge something, my version of it goes.

## Questions

1. May I open pull requests for the small fixes, one each?
2. Would you like settings for telling pee from poop, per box and per cat, with your rule as the default?
3. Would you like a check that tells a scale movement from a visit?
4. Can a write in your device controls wait for hours, until a sleeping box wakes up?
5. Could the weight sent to a box be the middle of the last three visits?
6. Is there anything in the demo you'd like?
7. Do you prefer "urination" and "defecation", or "pee" and "poop"?

# My plan for `modularity`

What my two boxes take from your `components/litterbox`, what stays mine, and what comes next.
It follows your answers of 30 December 2026. Where things are is in the [notes](MODULARITY-NOTES.md).

**State, 31 December 2026:** the mains box's firmware is built on your component and not installed. The battery box's isn't started.

## At a glance

| Topic | I use | In short |
| --- | --- | --- |
| Core | yours | `components/litterbox/` replaces my one big YAML |
| Packages | both | Yours, plus mine for my board, network and battery |
| Scale | yours | Your 10 Hz sensor. My `ScaleSource` stays in my fork, for `/setup` |
| Cats | yours | Added, renamed and removed while running |
| Saved values | both | Your `Kept<T>`, my way of restoring totals (PR 15) |
| Partitions | mine | Moving to yours would wipe the calibration and settings |
| Commands | yours | Your topics. My app may add an `id`, which `result` repeats |
| `stats`, `live` | both | Yours, plus my extra fields as optional ones |
| Calibration | both | Your MQTT actions, averaged (PR 19), plus my `/setup` page |
| Home Assistant | yours | With `discovery: false`, as Pet Assistant announces my boxes |
| Scoop | yours | It goes by `at`, with the last visit kept in flash (PR 17) |
| Visit record | both | Your `config.cats`, plus my fields |
| Visit analysis | mine for now | You get the filter for wrong readings (PR 18), and the lid later |
| Battery | both | `is_busy()`, totals through sleep and reading the calibration (PR 15 and 16). Sleep and updates stay mine |

## Totals after a restart

| What happened | Totals |
| --- | --- |
| Update, crash or waking from deep sleep | Kept |
| Power cut, weight within 20 g | Kept |
| Power cut, lighter or heavier | Unknown until the next clean |

After an update, a crash or deep sleep, more than 20 g lighter also makes them unknown.

## Order of work

1. **Your comments** on pull requests 15 to 20.
2. **Teach my Pet Assistant** the new messages. It has to take both forms, because my boxes move one at a time.
3. **Add updates through the app** to the mains firmware.
4. **Install it on the mains box,** with a tested way back.
5. **Offer the held and confirmed visits, and the fields of the visit record,** as pull requests of their own.
6. **Move the battery box,** after its bench test.

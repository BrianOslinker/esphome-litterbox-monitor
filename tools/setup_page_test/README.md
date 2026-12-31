# The setup page's tests

    tools/setup_page_test/run.sh                        # all tests below, and the box's judgement (setup_logic.h)
    node tools/setup_page_test/logic.test.js            # the calculations; prints ALL OK
    node tools/setup_page_test/flows.test.js            # the page against a pretend box, without a browser
    python3 tools/setup_page_test/mock.py --fast        # a pretend box on http://localhost:8781/setup

The page is assembled by `components/setup_page/pack.py`, for the box and the mock alike. The faults the mock can fake
are listed at the top of `mock.py`.

## Seen in a browser against the mock

At 375 px and at desktop width, 30 December 2026. No real box or phone.

- A whole calibration, from Start to "Done"; another by keyboard only (Tab and Enter), with focus moving to each new
  step's heading.
- Refused weights: empty field, "2 kg".
- `visit`: Start refused. `held=false`, before and after Save: "left too long", with and without "Nothing was saved".
- `moving`: "It keeps moving" after three tries; on a new box the page goes back to the empty plate.
- `silent`, `noweight` ("No weight seen"), `reversed` (saves a negative number of counts per kg), `known=false`.
- Zero check with the weight still on: refused. Finish with the box away, the lid off, moving, lighter and heavier
  ("Yes, that's the box" and "Not yet"), in doubt, and "away" for a box that arrives a second later.
- `restart`, `recal`: the measurements are thrown away. `lost`: shown as saved, one save sent.
- Page loaded again after the empty reading, during a Save whose answer was lost, and during a Finish: it goes on
  from there.
- Two tabs: the second Save is refused, one save sent.
- No contact: the banner shows, and goes when contact returns.
- Dark and light; no sideways scrolling; buttons 48 px high.
- The weights: all of them (box measured, lid as two weighings, cats), all skipped, box and lid typed, "No lid",
  each opened from the list of steps. Refused: a box of 0 g, 2 g or 19 g typed, "No lid came off", a cat of
  5400, a box weight the box won't take, a moving scale. The subtraction and the warning for two similar cats;
  clearing a cat's weight; a cat in the box ("not stored yet"); a lost answer; a cat name with HTML in it shows as
  text.
- `weights=false`: no optional steps, and calibration runs to "Done".
- A typed weight left by Skip is gone when the step is opened again; one left by going elsewhere is still there. "Calibration: saved" stays in a
  later session, and goes after someone else's calibration. `flash=false`: the page says the box uses the
  calibration without having stored it, also on the lost-hold and Done screens. A lost answer to Start or Measure:
  it goes on. "Stop: put the box back" on the first and Save screens. An untouched page sends no `here=1`.
- Back from each step that has it, also by keyboard and after a reload; a wrong typed weight corrected that way and
  saved; no Back while measuring, on "Saved" or once the box has the calibration. A box with litter: "Yes, use it",
  "Measure again", the typed weight's "Type it again", and "No, skip this".
- Corners, by real taps: after Save, from the list on the first screen of a calibrated box, and again after "Done";
  with `weights=false`; reloaded. The first state answer held back: only "Asking the box…", then the lost-contact
  message.
- The guided corners, at 375 px and desktop, light and dark, also by keyboard: all agreeing
  (`/sim?load=0`, measure the empty plate, `/sim?load=2000`, four times Measure), back right 34 g light
  (`/sim?errors=[0,0,0,-34]`, then `/sim?corner=1` to `corner=4` before each corner), Back, "Measure again", Skip,
  Stop, reload half-way.
- At 375 px: the start screen of a box in doubt (`/sim?doubt=true`) and its button, "Is the known weight still on the
  plate?", and the question about a lid as heavy as the box.
- The corner result, at 375 px and desktop, light and dark: all agreeing, one light, one heavy (`errors=[0,34,0,0]`),
  two out (`errors=[30,30,0,0]`), over 20 % (`errors=[0,0,-1100,0]`); "Measure again" in a square by keyboard.

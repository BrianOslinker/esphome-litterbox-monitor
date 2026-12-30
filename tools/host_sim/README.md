# Host simulation

Runs the real `litterbox-monitor.yaml` (scripts, filters, globals, lambdas) as a program on this computer, with a scripted
HX711 and a virtual clock: minutes of box time take well under a second.

    PATH="<esphome's python/bin>:$PATH" python3 tools/host_sim/test_sim.py            # build and run all
    ... test_sim.py --no-build Silent PowerUp.test_scooped                            # some of them

- `make_sim.py` swaps out what needs the chip: the HX711, network, clock and flash journal. The API actions are left out, so
  they are not tested here. Of `setup_page` only its `facts` lambda runs, not the component or its HTTP side.
- `stub/sim.h` describes the scenario file. `test_sim.py` has the scenarios.
- Readings are made up (a level plus white noise), so this tests the scripts, not how well a cat or a pee is recognised. Use
  a script of mine for that, which isn't in this repo.
- The build lands in `.esphome/host_sim/`, which git ignores.

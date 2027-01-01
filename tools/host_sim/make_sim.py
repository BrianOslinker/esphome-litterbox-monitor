#!/usr/bin/env python3
"""Turn litterbox-monitor.yaml into a program for this computer.

The scripts, filters, globals and lambdas are the real ones. Only what needs
the chip is swapped: the HX711 (scripted readings), the network, the clock and
the flash journal. Output goes to <out>/sim.yaml, ready for `esphome compile`.
"""
import re
import shutil
import sys
from pathlib import Path

HERE = Path(__file__).parent
REPO = HERE.parent.parent

DROP = {"esp32", "debug", "api", "mqtt", "ota", "wifi", "captive_portal", "web_server", "logger", "time"}

HEAD = """
host:
logger:
  level: INFO
time:
  - platform: host
    timezone: ${timezone}
    id: homeassistant_time
"""

BOOT = """
      - lambda: !lambda |-
          sim();
          if (getenv("SIM_FIRST")) {
            id(calibration_coefficient) = sim_env("SIM_COEF", SIM_COUNTS_PER_KG);
            id(calibration_tare) = sim_env("SIM_CALTARE", 0);
            id(calibration_timestamp) = (time_t) sim_env("SIM_CAL_AT", 0);
            id(saved_zero_drift) = sim_env("SIM_DRIFT", NAN);
            id(tare_value) = sim_env("SIM_TARE_G", 4000) / 1000.0f;
            id(auto_tare_value) = 0;
            id(saved_visits) = 3; id(saved_waste_weight) = 90; id(saved_litter_weight) = 2.0f;
            id(cat_weights)[0] = 5.4f; id(cat_weights)[1] = 7.2f;
@SWITCHES@          }
"""

DUMP = """
  - interval: 200ms
    then:
      - lambda: !lambda |-
          for (auto &p : sim().presses)
            if (!p.done && sim().t() >= p.at) {
              p.done = true;
              for (auto *b : App.get_buttons()) { char n[ENTITY_NAME_BUF_SIZE]; if (p.name == b->get_name_to(n).c_str()) b->press(); }
            }
          static std::string prev;
          char s[400];
          snprintf(s, sizeof(s), "\\"open\\":%d,\\"problem\\":%d,\\"activity\\":%d,\\"tare_g\\":%.0f,\\"visits\\":%.0f,"
                   "\\"waste\\":%.0f,\\"litter\\":%.2f,\\"full\\":%.1f,\\"box\\":%.0f,\\"box_seen\\":%.0f,\\"type\\":\\"%s\\",\\"daily\\":[%d,%d],\\"kg\\":[%.2f,%.2f],"
                   "\\"saved\\":[%.0f,%.0f,%.2f],\\"caltare\\":%.0f,\\"coef\\":%.0f",
                   (int) id(event_open), (int) (@PROBLEM@), (int) id(activity_detected).state,
                   (id(tare_value) + id(auto_tare_value)) * 1000, id(visits).state, id(waste_weight).state,
                   id(litter_weight).state, id(litter_full_weight).state, id(litterbox_weight).state,
                   id(measured_box_weight).state, id(elimination_type_sensor).state.c_str(), id(cat_daily_visits)[0],
                   id(cat_daily_visits)[1], id(cat_weights)[0], id(cat_weights)[1], id(saved_visits),
                   id(saved_waste_weight), id(saved_litter_weight), id(calibration_tare), id(calibration_coefficient));
          if (prev != s) printf("SIM {\\"t\\":%.1f,%s}\\n", sim().t(), s);
          prev = s;
"""


def drop_item(text, first):
    """Remove one `- platform: x` list item, up to the next one."""
    lines, out, skip = text.split("\n"), [], None
    for ln in lines:
        ind = len(ln) - len(ln.lstrip())
        if skip is not None and ln.strip() and ind <= skip:
            skip = None
        if ln.strip() == first:
            skip = ind
        if skip is None:
            out.append(ln)
    assert len(out) < len(lines), first
    return "\n".join(out)


def sub(text, old, new):
    assert text.count(old) == 1, (text.count(old), old)
    return text.replace(old, new)


def make(out):
    src = (REPO / "litterbox-monitor.yaml").read_text()
    parts = re.split(r"(?m)^(?=[a-z_0-9]+:)", src)
    text = "".join(p for p in parts if p.split(":")[0] not in DROP)
    for item in ("- platform: debug", "- platform: wifi_signal", "- platform: restart"):
        text = drop_item(text, item)
    text = sub(text, "    - mqtt_confirm.h\n", "")
    text = sub(text, "    - state_analyzer.h\n", "    - sim.h\n    - state_analyzer.h\n")
    text = re.sub(r"      - lambda: !lambda \|-\n          get_visit_store\(\)\.setup.*?\n          \}\);\n", "", text, flags=re.S)
    # Off unless the scenario turns them on, like a box fresh from an update.
    switches = "".join(f'            id({s}) = sim_env("SIM_{s.upper()}", 0) > 0;\n'
                       for s in ("auto_box_weight", "auto_full_litter") if f"id: {s}\n" in src)
    text = sub(text, "    then:\n      - script.execute: configure_box_monitor\n",
               "    then:" + BOOT.replace("@SWITCHES@", switches) + "      - script.execute: configure_box_monitor\n")
    text = re.sub(r"  - platform: hx711\n    id: hx711_analog_value\n.*?(?=  - platform: copy\n)",
                  "  - platform: template\n    id: hx711_analog_value\n    update_interval: 100ms\n"
                  "    lambda: 'float c; if (sim().read(&c)) return c; return {};'\n", text, count=1, flags=re.S)
    for name, old, new in (("Empty Box Weight", "0", "1680"), ("Lid Weight", "0", "491"),
                           ("Full Litter Weight", "0", "2.5")):
        head, tail = text.split(f'name: "{name}"\n', 1)
        text = head + f'name: "{name}"\n' + sub1(tail, f'initial_value: "{old}"', f'initial_value: "{new}"')
    dump = DUMP.replace("@PROBLEM@", "id(scale_problem).state" if "id: scale_problem" in src else "false")
    text = sub(text, "\ninterval:\n", "\ninterval:\n" + dump.lstrip("\n"))
    text += HEAD
    out.mkdir(parents=True, exist_ok=True)
    (out / "sim.yaml").write_text(text)
    for h in REPO.glob("*.h"):
        shutil.copy(h, out)
    for h in (HERE / "stub").glob("*.h"):
        shutil.copy(h, out)


def sub1(text, old, new):
    assert old in text
    return text.replace(old, new, 1)


if __name__ == "__main__":
    make(Path(sys.argv[1]) if len(sys.argv) > 1 else REPO / ".esphome" / "host_sim")

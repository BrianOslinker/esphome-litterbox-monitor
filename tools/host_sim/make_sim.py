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

DROP = {"esp32", "debug", "api", "mqtt", "ota", "wifi", "captive_portal", "web_server", "logger", "time",
        "external_components", "box_page",
        "scale_source", "setup_page"}

HEAD = """
host:
json:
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
          id(broker_connected).execute();
          if (getenv("SIM_FIRST")) {
            id(calibration_coefficient) = sim_env("SIM_COEF", SIM_COUNTS_PER_KG);
            id(calibration_tare) = sim_env("SIM_CALTARE", 0);
            id(calibration_timestamp) = (time_t) sim_env("SIM_CAL_AT", 0);
            id(saved_zero_drift) = sim_env("SIM_DRIFT", NAN);
            id(tare_value) = sim_env("SIM_TARE_G", 4000) / 1000.0f;
            id(auto_tare_value) = 0;
            id(saved_visits) = 3; id(saved_waste_weight) = 90; id(saved_litter_weight) = 2.0f;
            id(cat_weights)[0] = 5.4f; id(cat_weights)[1] = 7.2f;
          }
"""

DUMP = """
  - interval: 200ms
    then:
      - lambda: !lambda |-
          // setup_page's own `facts` lambda, judged as the component judges a request.
          static esphome::setup_page::State page;
          const auto facts = [](esphome::setup_page::Facts &x) {
@FACTS@
          };
          page.facts = {};
          facts(page.facts);
          page.held = box::setup_hold().on;
          page.weights = true;
          for (auto &p : sim().presses)
            if (!p.done && sim().t() >= p.at) {
              p.done = true;
              for (auto *b : App.get_buttons()) { char n[ENTITY_NAME_BUF_SIZE]; if (p.name == b->get_name_to(n).c_str()) b->press(); }
            }
          for (auto &o : sim().orders)
            if (!o.done && sim().t() >= o.at) {
              o.done = true;
              if (o.topic == "settings") id(settings_waiting) = o.text;
              else if (o.topic == "reconnect") id(broker_connected).execute();
              else if (o.topic == "calibration")
                json::parse_json(o.text, [](JsonObject c) { id(save_calibration).execute(c["zero"], c["per_kg"]); return true; });
              else if (o.topic == "cat")
                json::parse_json(o.text, [](JsonObject c) { id(set_cat).execute(c["slot"], c["kg"]); return true; });
              else if (o.topic == "box")
                json::parse_json(o.text, [](JsonObject c) { id(set_empty_box).execute(c["g"], c["measured"] | false); return true; });
              else if (o.topic == "page_box")
                json::parse_json(o.text, [](JsonObject c) {
                  float g;
                  bool measured;
                  const int code = esphome::setup_page::check_box(c["g"].as<std::string>(), c["measured"].as<std::string>(),
                                                                  page, &g, &measured);
                  printf("PAGEBOX %d\\n", code);
                  if (code == 200) id(set_empty_box).execute(g, measured);
                  return true;
                });
              else if (o.topic == "hold") {
                if (o.text == "on") id(setup_start).execute();
                else if (o.text == "touch") box::setup_hold().touched_ms = millis();
                else id(setup_finish).execute(o.text == "sure");
              }
              else id(take_clean).execute(o.text);
            }
          static std::string prev;
          char s[500];
          snprintf(s, sizeof(s), "\\"open\\":%d,\\"problem\\":%d,\\"activity\\":%d,\\"tare_g\\":%.0f,\\"visits\\":%.0f,"
                   "\\"waste\\":%.0f,\\"litter\\":%.2f,\\"full\\":%.1f,\\"type\\":\\"%s\\",\\"daily\\":[%d,%d],\\"kg\\":[%.2f,%.2f],"
                   "\\"saved\\":[%.0f,%.0f,%.2f],\\"caltare\\":%.0f,\\"coef\\":%.0f,\\"cals\\":%u,\\"step\\":\\"%s\\","
                   "\\"held\\":%d,\\"answer\\":%d,\\"finishing\\":%d",
                   (int) id(event_open), (int) (@PROBLEM@), (int) id(activity_detected).state,
                   (id(tare_value) + id(auto_tare_value)) * 1000, id(visits).state, id(waste_weight).state,
                   id(litter_weight).state, id(litter_full_weight).state, id(elimination_type_sensor).state.c_str(), id(cat_daily_visits)[0],
                   id(cat_daily_visits)[1], id(cat_weights)[0], id(cat_weights)[1], id(saved_visits),
                   id(saved_waste_weight), id(saved_litter_weight), id(calibration_tare), id(calibration_coefficient),
                   (unsigned) box::calibration_count(), id(calibration_step).state.c_str(),
                   (int) box::setup_hold().on, id(setup_answer), (int) page.facts.finishing);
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
    facts = re.search(r"(?ms)^  facts: !lambda \|-\n(.*?)^  on_start:", src).group(1)
    parts = re.split(r"(?m)^(?=[a-z_0-9]+:)", src)
    text = "".join(p for p in parts if p.split(":")[0] not in DROP)
    for item in ("- platform: debug", "- platform: wifi_signal", "- platform: internal_temperature", "- platform: restart"):
        text = drop_item(text, item)
    text = sub(text, "    - mqtt_confirm.h\n", "")
    text = text.replace("id(mqtt_client)", "sim_mqtt()")
    text = sub(text, "page.wifi = wifi::global_wifi_component->is_connected()", 'page.wifi = getenv("SIM_OFFLINE") == nullptr')
    text = sub(text, "id(status_page)", "sim_page()")
    text = re.sub(r"(?m)^ +web_server:\n +sorting_group_id: .*\n +sorting_weight: .*\n", "", text)
    text = sub(text, "id(reset_reason).state.c_str()", '"Software Reset"')
    text = sub(text, "id(wifi_signal_db).state", "-60.0f")
    text = sub(text, "id(chip_temp).state", "38.5f")
    text = sub(text, "    - state_analyzer.h\n", "    - sim.h\n    - state_analyzer.h\n")
    text = re.sub(r"      - lambda: !lambda \|-\n          get_visit_store\(\)\.setup.*?\n          \}\);\n", "", text, flags=re.S)
    text = sub(text, "const bool clock_ok = ", 'const bool clock_ok = !getenv("SIM_NO_CLOCK") && ')
    text, n = re.subn(r"  - interval: 1s\n    then:\n      - lambda: !lambda \|-\n          wifi::.*?: 900000\);\n", "", text, flags=re.S)
    assert n == 1, "Wi-Fi restart"
    text = sub(text, "    then:\n      - script.execute: configure_box_monitor\n",
               "    then:" + BOOT + "      - script.execute: configure_box_monitor\n")
    text = re.sub(r"  - platform: hx711\n    id: hx711_analog_value\n.*?(?=  - platform: copy\n)",
                  "  - platform: template\n    id: hx711_analog_value\n    update_interval: 100ms\n"
                  "    lambda: 'float c; if (sim().read(&c)) return c; return {};'\n", text, count=1, flags=re.S)
    for name, old, new in (("Empty Box Weight", "0", "1680"), ("Lid Weight", "0", "491"),
                           ("Full Litter Weight", "0", "2.5")):
        head, tail = text.split(f'name: "{name}"\n', 1)
        text = head + f'name: "{name}"\n' + sub1(tail, f'initial_value: "{old}"', f'initial_value: "{new}"')
    text = sub(text, "    - box_setup.h\n", "    - box_setup.h\n    - capture_math.h\n    - setup_logic.h\n")
    dump = DUMP.replace("@FACTS@", "\n".join("  " * 6 + ln[4:] for ln in facts.rstrip().split("\n")))
    dump = dump.replace("@PROBLEM@", "id(scale_problem).state" if "id: scale_problem" in src else "false")
    text = sub(text, "\ninterval:\n", "\ninterval:\n" + dump.lstrip("\n"))
    text += HEAD
    out.mkdir(parents=True, exist_ok=True)
    (out / "sim.yaml").write_text(text)
    for h in REPO.glob("*.h"):
        shutil.copy(h, out)
    shutil.copy(REPO / "components/scale_source/capture_math.h", out)
    logic = (REPO / "components/setup_page/setup_logic.h").read_text()
    (out / "setup_logic.h").write_text(sub(logic, '"../scale_source/capture_math.h"', '"capture_math.h"'))
    for h in (HERE / "stub").glob("*.h"):
        shutil.copy(h, out)


def sub1(text, old, new):
    assert old in text
    return text.replace(old, new, 1)


if __name__ == "__main__":
    make(Path(sys.argv[1]) if len(sys.argv) > 1 else REPO / ".esphome" / "host_sim")

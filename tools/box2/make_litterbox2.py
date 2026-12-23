"""Derive litterbox-2.yaml from box 1's litterbox-monitor.yaml.

Every replacement must match exactly once, so a change upstream in box 1's
file fails loudly here instead of producing a half-converted config.
"""
import re
import sys
from pathlib import Path

root = Path(sys.argv[1])
src = (root / "litterbox-monitor.yaml").read_text()
add = Path(sys.argv[2]).read_text()  # the box 2 blocks, split by "### <anchor>" lines
s = src


def once(old, new, count=1):
    global s
    n = s.count(old)
    if n != count:
        sys.exit(f"expected {count} match(es), found {n}: {old[:80]!r}")
    s = s.replace(old, new)


def between(start, end, new):
    """Replace from `start` (inclusive) up to `end` (exclusive)."""
    global s
    a = s.index(start)
    b = s.index(end, a)
    assert s.count(start) == 1
    s = s[:a] + new + s[b:]


blocks = {}
for part in re.split(r"^### ", add, flags=re.M)[1:]:
    name, _, body = part.partition("\n")
    blocks[name.strip()] = body

# --- header comment
s = blocks["header"] + s

# --- substitutions
once('''  # Root of the MQTT topics this device publishes under. Only the visit
  # record goes over MQTT; everything else stays on the native API.
  mqtt_topic: "cathealth/litterbox"
''', blocks["substitutions"])

# --- globals that must survive deep sleep (the low hold spans sleeps)
once('''  - id: low_hold_ms
    type: uint32_t
    initial_value: "0"
''', '''  - id: low_hold_ms
    type: uint32_t
    initial_value: "0"
    # Box 2: box2::now_ms(), which keeps counting through deep sleep.
    restore_value: True
''')
once('''  - id: low_ref_kg
    type: float
    initial_value: "0.0"
''', '''  - id: low_ref_kg
    type: float
    initial_value: "0.0"
    restore_value: True
''')

# --- esphome: block
once('''  name: litterbox
  friendly_name: Litterbox
  comment: Smart Litterbox
  includes:
    - state_analyzer.h
    - visit_blob.h
    - visit_store.h
''', '''  name: litterbox-2
  friendly_name: Battery Litter Box
  comment: "Status: /status. Calibration: /calibrate. Every setting: this page."
  includes:
    - state_analyzer.h
    - visit_blob.h
    - visit_store.h
    - box2_ota_logic.h
    - box2_power.h
''')
once('''    version: "esp32.hx711"
  on_boot:
    priority: -100
    then:
''', blocks["on_boot"])

# --- esp32 / logger / debug / api -> box 2 hardware
between("# Classic ESP32 with 4 MB flash.", "# Carries only the visit record", blocks["hardware"])

# --- mqtt
once('''  username: !secret mqtt_username
  password: !secret mqtt_password
''', '''  username: !secret litterbox2_mqtt_username
  password: !secret litterbox2_mqtt_password
''')
once('''  on_connect:
    - lambda: 'get_visit_store().kick();'
''', blocks["mqtt_connect"])

# --- ota / wifi / time
# Box 1's OTA inherits the API's key; box 2 has no API, so it gets its own.
once("""ota:
  - platform: esphome
    encryption:
""", """ota:
  - platform: esphome
    encryption:
      key: !secret litterbox2_ota_key
""")
between("wifi:\n  ssid: !secret wifi_ssid", "captive_portal:", blocks["wifi"])
once("  - platform: homeassistant\n    timezone: ${timezone}\n    id: homeassistant_time\n", blocks["time"])
once("id(homeassistant_time)", "id(sntp_time)", count=s.count("id(homeassistant_time)"))

# --- HX711
once('''  - platform: hx711
    id: hx711_analog_value
    name: "Analog sensor value"
    dout_pin: GPIO32
    clk_pin: GPIO33
    gain: 128
    update_interval: 100ms
''', '''  # Box 2: four HX711s, one per corner cell; the state is their trimmed sum
  # in counts, so the calibration below works as it does on box 1.
  - platform: quad_hx711
    id: hx711_analog_value
    name: "Analog sensor value"
    dout_pins:
      - GPIO${hx711_dout1_pin}
      - GPIO${hx711_dout2_pin}
      - GPIO${hx711_dout3_pin}
      - GPIO${hx711_dout4_pin}
    clk_pin: GPIO${hx711_sck_pin}
    update_interval: 100ms
    # Per-cell counts, averaged so MQTT isn't flooded (diagnostic, for the
    # corner calibration and for spotting a failing cell).
    cell_1:
      name: "Cell 1 Counts"
      filters: [throttle_average: 5s]
    cell_2:
      name: "Cell 2 Counts"
      filters: [throttle_average: 5s]
    cell_3:
      name: "Cell 3 Counts"
      filters: [throttle_average: 5s]
    cell_4:
      name: "Cell 4 Counts"
      filters: [throttle_average: 5s]
    on_snapshot:
      - text_sensor.template.publish:
          id: corner_snapshot
          state: !lambda return x;
''')
once('''          return (x - id(calibration_tare)) / id(calibration_coefficient);
''', '''          return (x - id(calibration_tare)) / id(calibration_coefficient);
      # Box 2: the HX711 was powered up moments ago and reads heavy for a
      # minute (cold offset, learned while asleep). Off on the warm-up trace.
      - lambda: return x - box2::warmup_correction_g() / 1000.0f;
''')
once('''      - lambda: !lambda |-
          // The box tracker runs on the absolute reading at all times, so it
''', '''      - lambda: !lambda |-
          // Box 2 bench: the warm-up trace logs this reading and nothing else runs.
          if (box2::boot().mode == box2::Mode::WARMUP_TRACE) {
            id(warmup_trace_sample).execute(x);
            return;
          }
          // The box tracker runs on the absolute reading at all times, so it
''')
once('''      - lambda: !lambda |- # Reading Stability
          static float prev_value = 0.0;
''', '''      - lambda: !lambda |- # Reading Stability
          // Box 2: start from the first reading, not 0, or every wake would
          // open an event (box 1 does this once per boot).
          static float prev_value = NAN;
          if (std::isnan(prev_value)) prev_value = x;
''')

# --- reset reason (debug component) -> gone
once('''  # Why the monitor last booted: power on, brownout, software, watchdog,
  # panic. A crash's backtrace also shows in the log on the first connect.
  - platform: debug
    reset_reason:
      name: "Reset Reason"
''', "")

# --- low hold across sleeps
once("millis() - id(low_hold_ms) <", "box2::now_ms() - id(low_hold_ms) <")
once("id(low_hold_ms) = millis() | 1;", "id(low_hold_ms) = box2::now_ms() | 1;")

# --- Calibrate Scale pressed twice without the weight: keep the old calibration
once('''                float new_coefficient = measured_raw / known_weight_kg;

                id(calibration_tare) =''', '''                float new_coefficient = measured_raw / known_weight_kg;
                if (!box2::plausible_coef(new_coefficient)) {
                  ESP_LOGE("calibration", "No weight seen (%.0f counts): calibration unchanged", measured_raw);
                  id(calibration_tare_temp) = 0;
                  id(calibration_step).publish_state("No weight seen – press to re-tare");
                  return;
                }

                id(calibration_tare) =''')
once('''new_coefficient);
            - text_sensor.template.publish:
                id: calibration_step
                state: "Calibrated"
''', '''new_coefficient);
                id(calibration_step).publish_state("Calibrated");
''')

# --- cells that failed before the first reading of this wake: keep the tare
once('''            id(tare_value) = id(hx711_raw_value).state - zero_kg;
            id(auto_tare_value) = 0;
''', '''            // Box 2: no reading yet on this wake (a cell failed): keep the tare.
            if (!std::isnan(id(hx711_raw_value).state)) {
              id(tare_value) = id(hx711_raw_value).state - zero_kg;
              id(auto_tare_value) = 0;
            }
''')

# --- Reset Clean and Tare before the first reading: keep the tare
once('''          id(tare_value) = id(hx711_raw_value).state;
          id(auto_tare_value) = 0;
          id(event_start) = 0;
''', '''          if (!std::isnan(id(hx711_raw_value).state)) {  // none yet since the start
            id(tare_value) = id(hx711_raw_value).state;
            id(auto_tare_value) = 0;
          }
          id(event_start) = 0;
''')

# --- a bump that woke it and left the box some grams lower is no scoop
once('''          const BoxEvent &box = get_box_monitor().finalize(duration, cat_event || continued);
''', '''          // Box 2: nor is a bump that woke it and was over by the first reading.
          float wake_g = id(wake_threshold).state;
          if (!(wake_g >= 30.0f)) wake_g = ${wake_threshold_g};
          const int box_duration = box2::missed_event().box_duration(duration, end_tared_kg * 1000.0f, wake_g);
          const BoxEvent &box = get_box_monitor().finalize(box_duration, cat_event || continued);
''')

# --- totals that are unknown stay so: every wake puts back the saved ones
once('''totals unknown until the next clean", delta_g);
''', '''totals unknown until the next clean", delta_g);
                  id(saved_visits) = id(saved_waste_weight) = id(saved_litter_weight) = NAN;
''')
once('''"No steady reading after power-up; totals stay unknown");
''', '''"No steady reading after power-up; totals stay unknown");
                  id(saved_visits) = id(saved_waste_weight) = id(saved_litter_weight) = NAN;
''')

# --- a wake from deep sleep is not a power cut
once('''                case ESP_RST_SW: case ESP_RST_PANIC: case ESP_RST_INT_WDT:
''', '''                // Box 2: a wake from deep sleep is the normal cycle, and
                // the check saw nothing it didn't wake for.
                case ESP_RST_DEEPSLEEP:
                case ESP_RST_SW: case ESP_RST_PANIC: case ESP_RST_INT_WDT:
''')

# --- a visit counts as sent once the broker is known to have it
once('''          get_visit_store().setup("visits", [](const char *data, size_t len) {
            return id(mqtt_client).publish("${mqtt_topic}/visit/last", data, len, 1, true);
          });
''', blocks["visit_publish"])

# --- box 2 entities, appended to the existing lists
for section in ("globals", "sensor", "text_sensor", "number", "button", "script"):
    once(f"\n{section}:\n", f"\n{section}:\n" + blocks[section])
once('''interval:
  - interval: 20ms
''', "interval:\n" + blocks["interval"] + "  - interval: 20ms\n")
s = s.rstrip("\n") + "\n\n" + blocks["tail"]

# --- ESPHome's own page (/?all=1): what is used most in groups at the top, the
# old calibration behind Show All. No names change here: settings are stored
# under a hash of their name, and a renamed Cell Trim would lose its value.
once('''  version: 3
  local: true
''', '''  version: 3
  local: true
  # Box 2: below -1, or they end up under ESPHome's own three groups.
  sorting_groups:
    - id: group_now
      name: "Now"
      sorting_weight: -30
    - id: group_setup
      name: "Set-up (first: calibrate at /calibrate)"
      sorting_weight: -20
    - id: group_bench
      name: "Bench tests"
      sorting_weight: -10
''')
GROUPS = {
    "group_now": ["Tared Weight", "Box State", "Battery Level", "Battery Voltage", "Battery Charge Rate",
                  "Sleep Status", "Stay Awake", "Sleep Now", "WiFi Signal"],
    "group_setup": ["Calibration Last Performed", "Empty Box Weight", "Set Empty Box Weight", "Lid Weight",
                    "${cats[0]} Known Weight", "${cats[1]} Known Weight", "Full Litter Weight",
                    "Set Full Litter Weight"],
    "group_bench": ["Debug Mode", "Check Report", "Clear Check Stats", "Bench Log Every", "Warm-up Trace",
                    "Warm-up Report", "Snapshot Weight", "Corner Snapshot", "Cell 1 Counts", "Cell 2 Counts",
                    "Cell 3 Counts", "Cell 4 Counts"],
}
for group, names in GROUPS.items():
    for weight, name in enumerate(names, 1):
        # Corner Snapshot is a button and its result.
        s, n = re.subn(rf'^( +)name: "{re.escape(name)}"\n',
                       lambda m: (f"{m[0]}{m[1]}web_server:\n{m[1]}  sorting_group_id: {group}\n"
                                  f"{m[1]}  sorting_weight: {weight}\n"), s, flags=re.M)
        if n != (2 if name == "Corner Snapshot" else 1):
            sys.exit(f"{name!r}: found {n} times")
for name in ("Calibrate Scale", "Calibration Known Weight"):
    once(f'    name: "{name}"\n', f'    name: "{name}"\n    disabled_by_default: true\n')


(root / "litterbox-2.yaml").write_text(s)
print("wrote", root / "litterbox-2.yaml", len(s.splitlines()), "lines")

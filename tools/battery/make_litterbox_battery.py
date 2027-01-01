"""Derive litterbox-battery.yaml from the mains box's litterbox-monitor.yaml.

Every replacement must match exactly once, so a change upstream in the mains box's
file fails loudly here instead of producing a half-converted config.
"""
import re
import sys
from pathlib import Path

root = Path(sys.argv[1])
src = (root / "litterbox-monitor.yaml").read_text()
add = Path(sys.argv[2]).read_text()  # the battery box's blocks, split by "### <anchor>" lines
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
    # Battery box: battery::now_ms(), which keeps counting through deep sleep.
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
once('''  - id: refill_ms
    type: uint32_t
    initial_value: "0"
''', '''  - id: refill_ms
    type: uint32_t
    initial_value: "0"
    restore_value: True  # Battery box: battery::now_ms(), as above
''')
once('''    initial_value: "{0.0, NAN, NAN, NAN, NAN}"
''', '''    initial_value: "{0.0, NAN, NAN, NAN, NAN}"
    restore_value: True
''')
once('''  - id: raise_ms
    type: uint32_t
    initial_value: "0"
''', '''  - id: raise_ms
    type: uint32_t
    initial_value: "0"
    restore_value: True  # Battery box: battery::now_ms(), as above
''')
once('''    initial_value: "{NAN, NAN}"
''', '''    initial_value: "{NAN, NAN}"
    restore_value: True
''')

# --- esphome: block
once('''  name: litterbox
  friendly_name: Litterbox
  comment: Smart Litterbox
  # Actions that answer their caller.
  min_version: 2025.12.0
  includes:
    - state_analyzer.h
    - visit_blob.h
    - visit_store.h
    - visit_time.h
    - mqtt_confirm.h
    - scale_watch.h
    - wobble_meter.h
''', '''  name: litterbox-2
  friendly_name: Battery Litter Box
  comment: "Status: /status. Calibration: /calibrate. Every setting: this page."
  includes:
    - state_analyzer.h
    - visit_blob.h
    - visit_store.h
    - visit_time.h
    - scale_watch.h
    - wobble_meter.h
    - battery_ota_logic.h
    - battery_power.h
    - chip_temp.h
    - battery_remote.h
''')
once('''    version: "esp32.hx711"
  on_boot:
    priority: -100
    then:
''', blocks["on_boot"])

# After a deep sleep battery_after_boot and event_missing look for a cat that was
# there from the start, and show the box tracker the level it slept at first.
once('''      - script.execute: catch_early_cat
''', '''      - lambda: |-
          // Kept through sleep, but their clock starts again after a power cut.
          if (battery::from_before_power_cut(id(low_hold_ms), battery::now_ms())) id(low_hold_ms) = 0;
          if (battery::from_before_power_cut(id(refill_ms), battery::now_ms())) id(refill_ms) = 0;
          if (battery::from_before_power_cut(id(raise_ms), battery::now_ms())) id(raise_ms) = 0;
      - lambda: 'if (esp_reset_reason() != ESP_RST_DEEPSLEEP) id(catch_early_cat).execute();'
''')

# --- esp32 / logger / debug / api -> battery box hardware
between("# Classic ESP32 with 4 MB flash.", "# Carries only the visit record", blocks["hardware"])

# --- mqtt
once('''  username: !secret mqtt_username
  password: !secret mqtt_password
''', '''  username: !secret litterbox2_mqtt_username
  password: !secret litterbox2_mqtt_password
  # A cancelled order must not be carried out on the next wake.
  clean_session: true
''')
once('''  on_connect:
    - lambda: 'get_visit_store().kick();'
''', blocks["mqtt_connect"])

# --- ota / wifi / time
# The mains box's OTA inherits the API's key; the battery box has no API, so it gets its own.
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
''', '''  # Battery box: four HX711s, one per corner cell; the state is their trimmed sum
  # in counts, so the calibration below works as it does on the mains box.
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
      # Battery box: the HX711 was powered up moments ago and reads heavy for a
      # minute (cold offset, learned while asleep). Off on the warm-up trace.
      - lambda: return x - battery::warmup_correction_g() / 1000.0f;
''')
once('''      - lambda: !lambda |-
          // The box tracker runs on the absolute reading at all times, so it
''', '''      - lambda: !lambda |-
          // Battery box bench: the warm-up trace logs this reading and nothing else runs.
          if (battery::boot().mode == battery::Mode::WARMUP_TRACE) {
            id(warmup_trace_sample).execute(x);
            return;
          }
          // The box tracker runs on the absolute reading at all times, so it
''')
once('''      - lambda: !lambda |- # Reading Stability
          static float prev_value = 0.0;
''', '''      - lambda: !lambda |- # Reading Stability
          // Battery box: start from the first reading, not 0, or every wake would
          // open an event (the mains box does this once per boot).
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
once("millis() - id(low_hold_ms) <", "battery::now_ms() - id(low_hold_ms) <")
once("id(low_hold_ms) = millis() | 1;", "id(low_hold_ms) = battery::now_ms() | 1;")
once("millis() - id(refill_ms) >=", "battery::now_ms() - id(refill_ms) >=")
once("id(refill_ms) = millis() | 1;", "id(refill_ms) = battery::now_ms() | 1;")
once("millis() - id(raise_ms) >=", "battery::now_ms() - id(raise_ms) >=")
once("id(raise_ms) = millis() | 1;", "id(raise_ms) = battery::now_ms() | 1;")

# --- a bump that woke it and left the box some grams lower is no scoop
once('''          BoxEvent box = get_box_monitor().finalize(duration, cat_event || continued);
''', '''          // Battery box: nor is a bump that woke it and was over by the first reading.
          const float wake_g = battery::wake_threshold(id(wake_threshold).state, ${wake_threshold_g});
          const int box_duration = battery::missed_event().box_duration(duration, end_tared_kg * 1000.0f, wake_g);
          BoxEvent box = get_box_monitor().finalize(box_duration, cat_event || continued);
          id(lid_off_level) = box.lid_off ? box.level_g : NAN;
          if (!silent) id(load_tared) = false;
''')
once('''two timeouts; taring without counting waste", end_tared_kg);
''', '''two timeouts; taring without counting waste", end_tared_kg);
              id(load_tared) = true;
''')
once('''          id(low_hold_ms) = 0;
          id(refill_ms) = 0;
''', '''          id(low_hold_ms) = 0;
          id(load_tared) = false;
          id(refill_ms) = 0;
''')

# --- the box tracker starts over at every wake: tell it the lid was off
once('''      - script.execute: configure_box_monitor
      - text_sensor.template.publish:
''', '''      - script.execute: configure_box_monitor
      - lambda: |-
          // After a power cut nobody knows, and the litter weight is unknown too.
          if (esp_reset_reason() == ESP_RST_POWERON || esp_reset_reason() == ESP_RST_BROWNOUT) id(lid_off_level) = NAN;
          get_box_monitor().resume_lid_off(id(lid_off_level));
      - text_sensor.template.publish:
''')

# --- a top-up on top of waste: the waste is not litter
once('''              id(refill_was)[3] = id(refill_was)[4] = NAN;
              id(litter_weight).publish_state(level_kg - box_kg);
''', '''              id(refill_was)[3] = id(refill_was)[4] = NAN;
              id(litter_weight).publish_state(level_kg - box_kg - (box.scooped || std::isnan(id(waste_weight).state)
                                                                       ? 0.0f : id(waste_weight).state / 1000.0f));
''')

# --- nor when a refill, or a raise of Full Litter Weight, is taken back
once('''          const float left_kg = level_kg - box_kg;
''', '''          const float left_kg = level_kg - box_kg - (std::isnan(id(waste_weight).state) ? 0.0f : id(waste_weight).state / 1000.0f);
''')

# --- a wake from deep sleep is not a power cut
once('''                case ESP_RST_SW: case ESP_RST_PANIC: case ESP_RST_INT_WDT:
''', '''                // Battery box: a wake from deep sleep is the normal cycle, and
                // the check saw nothing it didn't wake for.
                case ESP_RST_DEEPSLEEP:
                case ESP_RST_SW: case ESP_RST_PANIC: case ESP_RST_INT_WDT:
''')

# --- a visit counts as sent once the broker is known to have it
once('''          get_visit_store().setup("visits", [](const char *data, size_t len) {
            // Local: only the broker's confirmation takes it off the journal.
            return mqtt_publish_confirmed(*id(mqtt_client), "${mqtt_topic}/visit/last", data, len, true);
          });
''', blocks["visit_publish"])

# --- battery box entities, appended to the existing lists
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
  # Battery box: below -1, or they end up under ESPHome's own three groups.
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


# --- the recording says which cell trims and which firmware it was made with
once('''          blob_cfg.calibration.zero_drift_g = id(saved_zero_drift);
''', '''          blob_cfg.calibration.zero_drift_g = id(saved_zero_drift);
          blob_cfg.calibration.trims = id(hx711_analog_value).trims();
          blob_cfg.calibration.trim_count = quadhx::CH;
''')
once('''          blob_end.version = ESPHOME_PROJECT_VERSION;
''', '''          blob_end.version = ESPHOME_PROJECT_VERSION;
          blob_end.build = battery::running_build();
''')

if re.search(r"^ *(- +)?platform: *[\"']?internal_temperature\b", s, re.M):
    sys.exit("internal_temperature leaves the chip's sensor on in deep sleep: see chip_temp.h")

(root / "litterbox-battery.yaml").write_text(s)
print("wrote", root / "litterbox-battery.yaml", len(s.splitlines()), "lines")

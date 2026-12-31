// Plays one scenario through components/litterbox and prints what the box does.
// test_sim.py builds and runs it; README.md has the scenario format.
#include <ArduinoJson.h>

#include <unistd.h>

#include <fstream>
#include <random>
#include <sstream>

#include "litterbox.h"

using namespace esphome;
using namespace esphome::litterbox;

static float env(const char *k, float d) {
  const char *v = getenv(k);
  return v ? atof(v) : d;
}
static bool is(const char *k, const char *want) {
  const char *v = getenv(k);
  return v && !strcmp(v, want);
}

struct Step { double from, to; enum { LEVEL, SILENT, STUCK } kind; float g, noise; };
struct Order { double at; std::string topic, text; };

/** The pretend scale and the messages, by the scenario file. */
struct Story {
  static constexpr float COUNTS_PER_KG = 20000;
  std::vector<Step> steps;
  std::vector<Order> orders;
  size_t next{0};
  double end{0};
  std::mt19937 rng{1};
  float last{0};

  Story() {
    std::ifstream f(getenv("SIM_SCENARIO"));
    std::string line;
    while (std::getline(f, line)) {
      std::istringstream s(line);
      std::string a, b;
      if (!(s >> a) || a[0] == '#') continue;
      if (a == "press" || a == "order" || a == "clock") {
        if (a == "order") s >> a;
        std::getline(s >> std::ws, b);
        orders.push_back({end, a, b});
        continue;
      }
      const double d = atof(a.c_str());
      s >> b;
      Step st{end, end + d, Step::LEVEL, 0, 0.5f};
      if (b == "silent") st.kind = Step::SILENT;
      else if (b == "stuck") st.kind = Step::STUCK;
      else {
        st.g = atof(b.c_str());
        if (float noise; s >> noise) st.noise = noise;
      }
      steps.push_back(st);
      end += d;
    }
  }
  bool read(double now, float *counts) {
    for (auto &s : steps) {
      if (now >= s.to) continue;
      if (s.kind == Step::SILENT) return false;
      if (s.kind == Step::LEVEL)
        last = roundf((s.g + std::normal_distribution<float>(0, s.noise)(rng)) / 1000 * COUNTS_PER_KG);
      *counts = last;
      return true;
    }
    return false;
  }
};

/** Flash between two runs, in SIM_FLASH. */
static void load_flash(const std::string &path) {
  std::ifstream f(path, std::ios::binary);
  uint32_t key, n;
  while (f.read((char *) &key, 4) && f.read((char *) &n, 4)) {
    std::vector<uint8_t> v(n);
    f.read((char *) v.data(), n);
    fake_flash.flash[key] = v;
  }
  fake_flash.lose_ram();
}
static void store_flash(const std::string &path) {
  std::ofstream f(path, std::ios::binary);
  for (auto &[key, v] : fake_flash.flash) {
    const uint32_t n = v.size();
    f.write((const char *) &key, 4).write((const char *) &n, 4).write((const char *) v.data(), n);
  }
}
template<typename T> void seed(uint32_t yaml_key, T value) {
  Kept<T> kept(yaml_key);
  kept.load();
  kept.value = value;
  kept.save();
}

int main() {
  Story story;
  const std::string flash = getenv("SIM_FLASH");
  fake_reset_reason = is("SIM_RESET", "software") ? ESP_RST_SW : ESP_RST_POWERON;
  fake_clock_set = !getenv("SIM_NO_CLOCK");
  fake_journal.assign(0x80000, 0xFF);
  load_flash(flash);

  Setting box_g(1680), full(2.5f), interval(30), threshold(4), known(1000), still(1.5f), lid(491);
  Litterbox box;
  if (getenv("SIM_FIRST")) {
    // Under the keys of the YAML globals: what the box finds the first time it runs this.
    seed<float>(0x0464cb1a, env("SIM_COEF", Story::COUNTS_PER_KG));
    seed<float>(0xacd3505d, env("SIM_CALTARE", 0));
    seed<time_t>(0x57e0ee1e, env("SIM_CAL_AT", 0));
    seed<float>(0x034e6f5f, env("SIM_DRIFT", NAN));
    seed<float>(0x4689a7c0, env("SIM_TARE_G", 4000) / 1000);
    seed<float>(0x6e5bf7e4, 3);
    seed<float>(0x008f16ac, 90);
    seed<float>(0x66a0c2fd, 2.0f);
    seed<std::array<float, MAX_CATS>>(0x1c784294, {5.4f, 7.2f});
    global_preferences->sync();
  }

  sensor::Sensor scale, waste, visits, litter, level, other[17];
  text_sensor::TextSensor type, text[4];
  binary_sensor::BinarySensor activity, binary[5];
  event::Event maintenance;
  time::RealTimeClock clock;
  std::vector<std::unique_ptr<CatSensor>> cats;
  box.set_visit_sink([](const char *data, size_t len) {
    uint32_t samples;
    memcpy(&samples, data + 4, 4);
    printf("REC %.*s\n", (int) (len - 8 - 2 * samples), data + 8 + 2 * samples);
    return true;
  });
  box.set_scale(&scale);
  box.set_clock(&clock);
  for (size_t i = 0; i < MAX_CATS; i++) {
    for (const char *what : {"Weight", "Daily Visits", "Daily Pee", "Daily Poops"})
      cats.push_back(std::make_unique<CatSensor>(what));
    box.set_cat_sensors(i, cats[4 * i].get(), cats[4 * i + 1].get(), cats[4 * i + 2].get(), cats[4 * i + 3].get());
  }
  box.set_first_cats({"Luna", "Milo"});
  box.set_waste_weight(&waste);
  box.set_visits_since_clean(&visits);
  box.set_litter_remaining(&litter);
  box.set_litter_level(&level);
  int n = 0;
  for (auto set : {&Litterbox::set_litter_added, &Litterbox::set_deep_clean_timer, &Litterbox::set_deep_clean_due,
                   &Litterbox::set_event_duration, &Litterbox::set_elimination_std_dev, &Litterbox::set_scale_wobble,
                   &Litterbox::set_measured_box_weight, &Litterbox::set_zero_drift, &Litterbox::set_tared_weight,
                   &Litterbox::set_raw_weight, &Litterbox::set_unfiltered_weight,
                   &Litterbox::set_calibration_last_performed, &Litterbox::set_still_stretch,
                   &Litterbox::set_scale_noise, &Litterbox::set_min_still_limit})
    (box.*set)(&other[n++]);
  box.set_elimination_type(&type);
  box.set_state_machine(&text[0]);
  box.set_box_state(&text[1]);
  box.set_scale_noise_test(&text[2]);
  box.set_calibration_step(&text[3]);
  box.set_activity(&activity);
  box.set_occupancy(&binary[0]);
  box.set_vibration(&binary[1]);
  box.set_cat_event(&binary[2]);
  box.set_base_stability(&binary[3]);
  box.set_scale_problem(&binary[4]);
  box.set_maintenance(&maintenance);
  box.set_empty_box_weight(&box_g);
  box.set_full_litter_weight(&full);
  box.set_litter_change_interval(&interval);
  box.set_classification_threshold(&threshold);
  box.set_calibration_known_weight(&known);
  box.set_still_limit(&still);
  box.set_lid_weight(&lid);
  // As litterbox-mains.yaml and the component's defaults set them.
  box.set_vibration_off_delay(4);
  box.set_vibration_threshold(0.02f);
  box.set_activity_off_delay(4);
  box.set_spike_threshold(4);
  box.set_event_timeout(120);
  box.set_min_clean_event_duration(30);
  box.set_min_clean_event_weight(-20);
  box.set_box_off_tolerance(100);
  box.set_box_empty_tolerance(150);
  box.set_monitor_lift_threshold(1000);
  box.set_lift_return_tolerance(100);
  box.set_min_top_up_weight(300);
  box.set_top_up_settle_time(30);
  box.set_wobble_threshold(100);
  box.set_calibration_noise(250);
  box.set_scale_silent_after(10);
  box.set_lid_tolerance(30);
  box.set_lid_hold_time(240);
  box.set_dig_time(20);
  box.set_duration_rule_cat("Luna");
  box.set_duration_rule_pee_max(10);
  box.set_duration_rule_min_still(3);
  box.set_duration_rule_min_still_low(5);

  for (Setting *s : {&box_g, &full, &interval, &threshold, &known, &still, &lid}) s->setup();
  box.setup();

  std::map<std::string, ActionButton> buttons;
  for (auto &[name, action] : std::map<std::string, ButtonAction>{{"Reset Clean", ButtonAction::RESET_CLEAN},
                                                                  {"Reset Deep Clean Timer", ButtonAction::RESET_DEEP_CLEAN},
                                                                  {"Calibrate Scale", ButtonAction::CALIBRATE},
                                                                  {"Measure Scale Noise", ButtonAction::MEASURE_NOISE},
                                                                  {"Set Empty Box Weight", ButtonAction::WEIGH_EMPTY_BOX},
                                                                  {"Set Full Litter Weight", ButtonAction::TAKE_AS_FULL}})
    buttons.emplace(name, ActionButton(&box, action));

  const auto order = [&](const Order &o) {
    if (auto b = buttons.find(o.topic); b != buttons.end()) return static_cast<button::Button &>(b->second).press_action();
    JsonDocument d;
    deserializeJson(d, o.text);
    if (o.topic == "settings") {
      if (d["auto_box_weight"].is<bool>()) box.set_auto_box_weight(d["auto_box_weight"]);
      if (d["auto_full_litter"].is<bool>()) box.set_auto_full_litter(d["auto_full_litter"]);
      if (d["litter_full_kg"].is<float>()) full.change(d["litter_full_kg"]);
      if (d["box_g"].is<float>()) box_g.change(d["box_g"]);
    } else if (o.topic == "clean") {
      if (d["do"] == "scoop") box.reset_clean();
      else box.reset_deep_clean(d["at"] | 0);
    } else if (o.topic == "calibration") box.set_calibration(d["zero"], d["per_kg"]);
    else if (o.topic == "cat") box.set_cat_weight(d["slot"], d["kg"]);
    else if (o.topic == "box") box.set_empty_box(d["g"], d["measured"] | false);
    else if (o.topic == "hold") {
      if (o.text == "on") box.setup_start();
      else if (o.text == "touch") box.setup_touch();
      else box.setup_finish(o.text == "sure");
    } else {
      printf("Unknown: %s\n", o.topic.c_str());
      _exit(2);
    }
  };

  std::string prev;
  for (;;) {
    fake_ms += 10;
    const double t = fake_ms / 1000.0;
    if (t > story.end) break;
    box.loop();
    box.run_timers();
    if (fake_ms % 60000 == 0) global_preferences->sync();  // flash_write_interval
    if (fake_ms % 1000 == 0) run_task_once();
    if (float counts; fake_ms % 100 == 0 && story.read(t, &counts)) scale.publish_state(counts);
    if (fake_ms % 200) continue;
    while (story.next < story.orders.size() && t >= story.orders[story.next].at) {
      Order o = story.orders[story.next++];
      if (o.topic == "clock") {
        fake_clock_set = true;
        fake_day = atoi(o.text.c_str());
        clock.on_sync();
        continue;
      }
      if (o.topic == "press") o.topic = o.text;
      order(o);
    }
    const bool litter_now = box.weighs_litter() && !std::isnan(box.status().litter_now_kg);
    char s[700];
    snprintf(s, sizeof(s),
             "\"open\":%d,\"problem\":%d,\"activity\":%d,\"tare_g\":%.0f,\"visits\":%.0f,\"waste\":%.0f,\"litter\":%.2f,"
             "\"full\":%.1f,\"type\":\"%s\",\"daily\":[%d,%d],\"kg\":[%.2f,%.2f],\"saved\":[%.0f,%.0f,%.2f],"
             "\"caltare\":%.0f,\"coef\":%.0f,\"cals\":%u,\"step\":\"%s\",\"held\":%d,\"answer\":%d,\"finishing\":%d,"
             "\"box_g\":%.0f,\"measured_box_g\":%.0f,\"litter_added_g\":%.0f,"
             "\"lid_off\":%d,\"auto_box_weight\":%d,\"auto_full_litter\":%d,\"litter_now\":%s",
             box.event_open(), box.scale_problem(), activity.state, (box.tare_.value + box.auto_tare_.value) * 1000,
             visits.state, waste.state, litter.state, full.state, type.state.c_str(), box.daily_visits_.value[0],
             box.daily_visits_.value[1], box.cat_weights_.value[0], box.cat_weights_.value[1],
             box.totals_.value.visits, box.totals_.value.waste_g, box.totals_.value.litter_kg,
             box.calibration_tare_.value, box.calibration_coefficient_.value, (unsigned) box.calibration_count(),
             text[3].state.c_str(), box.setting_up(), (int) box.setup_answer(), box.setup_finishing(), box_g.state,
             box.measured_box_g_.value, box.litter_added_g_,
             get_box_monitor().lid_off(), box.auto_box_weight(), box.auto_full_litter(), litter_now ? "true" : "null");
    if (prev != s) printf("SIM {\"t\":%.1f,%s}\n", t, s);
    prev = s;
  }
  run_task_once();
  if (get_visit_store().held()) printf("HELD %d\n", get_visit_store().held());
  if (is("SIM_END", "restart")) {
    box.on_shutdown();
    global_preferences->sync();
  }
  store_flash(flash);
  fflush(stdout);
  _exit(0);
}

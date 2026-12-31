// The two pages' handlers against a whole box. Made-up weights.
#include "../totals_test/test_box.h"
#include "esphome/components/box_page/box_page.h"
#include "esphome/components/setup_page/setup_page.h"

struct FakeScale : scale_source::ScaleSource {
  int captures = 0;
  uint8_t cells() const override { return 1; }
  void start_capture(uint32_t) override { captures++; }
  bool capture(scale_source::Capture *) const override { return false; }
  bool measuring() const override { return false; }
  float live() const override { return 0; }
  uint8_t missing_mask() const override { return 0; }
};

static web_server_base::WebServerBase base;

struct Pages {
  Box b{ESP_RST_POWERON};
  FakeScale scale;
  setup_page::SetupPage setup{&base};
  box_page::BoxPage status{&base};
  Pages() {
    setup.set_litterbox(&b.box), setup.set_scale(&scale);
    status.set_litterbox(&b.box), status.set_title("Test \"Box\"");
    setup.setup(), status.setup();
  }
  /** A calibrated box with its litter, at rest. */
  void in_use() {
    b.calibrate();
    b.at(LEVEL_G, 20);
    b.box.reset_clean();
    at(LEVEL_G, 120);
  }
  void loop() {
    while (!deferred.empty()) {
      auto f = deferred.front();
      deferred.pop_front();
      f();
    }
    setup.loop(), status.loop();
    status.run_timers();
  }
  void at(float g, float s) {
    for (int i = 0; i < s * 2; i++) b.at(g, 0.5f), loop();
  }
  static AsyncWebServerRequest call(AsyncWebHandler &page, int method, const char *url,
                                    std::map<std::string, std::string> args = {}) {
    AsyncWebServerRequest r;
    r.method_ = method, r.url = url, r.args = std::move(args);
    NEAR(page.canHandle(&r), true, 0);
    page.handleRequest(&r);
    return r;
  }
  std::string state() { return call(setup, HTTP_GET, "/setup/state").body; }
  std::string shown() { return call(status, HTTP_GET, "/status/state").body; }
  int post(const char *url, std::map<std::string, std::string> args = {}) {
    const int code = call(setup, HTTP_POST, url, std::move(args)).code;
    loop();
    return code;
  }
};

#define HAS(text, what) \
  do { \
    const std::string t_ = (text), w_ = (what); \
    if (t_.find(w_) == std::string::npos) { \
      printf("  line %d: no %s in %s\n", __LINE__, w_.c_str(), t_.c_str()); \
      failures++; \
    } \
  } while (0)

static void test_status() {
  Pages p;
  NEAR(p.call(p.status, HTTP_GET, "/status/state").code, 503, 0);
  p.at(0, 5);
  HAS(p.shown(), "\"name\":\"Test \\\"Box\\\"\",\"kg\":null,\"calibrated\":false,\"cat\":false,");
  p.in_use();
  HAS(p.shown(), "\"kg\":5.000,\"calibrated\":true,");
  HAS(p.shown(), "\"lid_off\":false,\"visit\":false,\"held\":0,\"problem\":false,");
  HAS(p.shown(), "\"wobble_max\":100,");
  HAS(p.shown(), "\"fw\":\"9c41e07b\",");
  HAS(p.shown(), "\"reset\":\"power-on event\",\"cal\":\"/setup\"}");
  p.at(LEVEL_G + CAT_G, 20);
  HAS(p.shown(), "\"cat\":true,");
  HAS(p.shown(), "\"visit\":true,");
}

static void test_restart() {
  Pages p;
  NEAR(p.call(p.status, HTTP_POST, "/status/restart").code, 200, 0);
  p.loop();
  NEAR(App.reboots, 0, 0);
  p.at(0, 1);
  NEAR(App.reboots, 1, 0);
}

static void test_calibrate_from_the_page() {
  Pages p;
  p.b.counts_per_kg = 20000;
  p.at(0, 5);
  NEAR(p.post("/setup/start"), 200, 0);
  NEAR(p.b.box.setting_up(), true, 0);
  HAS(p.state(), "\"held\":true");
  NEAR(p.post("/setup/measure"), 200, 0);
  NEAR(p.scale.captures, 1, 0);
  NEAR(p.post("/setup/save", {{"zero", "0"}, {"per_kg", "20000"}, {"boot", "4242"}, {"gen", "0"}}), 200, 0);
  NEAR(p.b.box.calibration_count(), 1, 0);
  NEAR(p.b.box.calibration().counts_per_kg, 20000, 0.1);
  p.at(0, 5);
  HAS(p.state(), "\"saved\":1");
  p.at(BOX_G, 10);
  NEAR(p.post("/setup/box", {{"g", "1600"}, {"measured", "0"}}), 200, 0);
  NEAR(p.b.box_g.state, 1600, 0);
  NEAR(p.post("/setup/lid", {{"g", "400"}}), 200, 0);
  NEAR(p.b.lid.state, 400, 0);
  NEAR(p.post("/setup/cat", {{"slot", "0"}, {"kg", "4.2"}}), 200, 0);
  NEAR(p.b.box.cat_weight(0), 4.2, 0.001);
  p.at(BOX_G, 5);
  HAS(p.state(), "{\"slot\":0,\"name\":\"Luna\",\"kg\":4.2");
  NEAR(p.state().find("\"slot\":1") == std::string::npos, true, 0);  // an empty place
  NEAR(p.post("/setup/finish", {{"sure", "1"}}), 200, 0);
  p.at(BOX_G, 30);
  NEAR(p.b.box.setting_up(), false, 0);
  NEAR((int) p.b.box.setup_answer(), (int) HoldAnswer::OK, 0);
}

static void test_the_page_keeps_the_hold() {
  Pages p;
  p.in_use();
  p.post("/setup/start");
  NEAR(p.b.box.setting_up(), true, 0);
  for (int i = 0; i < 20; i++) p.at(LEVEL_G, 60), p.call(p.setup, HTTP_GET, "/setup/state", {{"here", "1"}});
  NEAR(p.b.box.setting_up(), true, 0);
  p.at(LEVEL_G, HOLD_MS / 1000 + 120);
  NEAR(p.b.box.setting_up(), false, 0);
}

static void test_changed_box_says_by_how_much() {
  Pages p;
  p.in_use();
  p.post("/setup/start");
  p.at(LEVEL_G + 900, 5);
  p.post("/setup/finish", {{"sure", "0"}});
  p.at(LEVEL_G + 900, 30);
  HAS(p.state(), "\"answer\":\"changed\"");
  HAS(p.state(), "\"diff_g\":900");
}

int main() {
  const Test tests[] = {T(status), T(restart), T(calibrate_from_the_page), T(the_page_keeps_the_hold),
                        T(changed_box_says_by_how_much)};
  return run_tests(tests);
}

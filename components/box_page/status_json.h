#pragma once
// What /status/state answers (status.html reads it). Free of ESPHome, for the host tests.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

namespace esphome::box_page {

struct Status {
  const char *name = "";
  float kg = NAN;  // on the scale; NAN while unknown
  bool calibrated = false, cat = false, lid_off = false, visit = false;
  const char *box_state = nullptr;
  int held = 0;  // visits whose time a restart would lose
  bool problem = false, unstable = false;
  uint32_t cal_at = 0;  // Unix seconds; 0 = not known
  float drift_g = NAN, wobble_g = NAN, wobble_max_g = NAN, rssi = NAN;
  bool broker = false;
  int pending = 0;
  bool clock = false;
  const char *fw = nullptr, *reset = nullptr;
  uint32_t uptime_s = 0;
};

inline void put_text(std::string &out, const char *s) {
  if (s == nullptr) {
    out += "null";
    return;
  }
  out += '"';
  for (; *s != '\0'; s++) {
    if (*s == '"' || *s == '\\') out += '\\';
    out += static_cast<unsigned char>(*s) < 0x20 ? ' ' : *s;
  }
  out += '"';
}

inline std::string status_json(const Status &s) {
  std::string out = "{";
  auto key = [&out](const char *k) {
    if (out.size() > 1) out += ',';
    out += '"';
    out += k;
    out += "\":";
  };
  auto text = [&](const char *k, const char *v) { key(k), put_text(out, v); };
  auto flag = [&](const char *k, bool v) { key(k), out += v ? "true" : "false"; };
  auto num = [&](const char *k, double v, int decimals) {
    char buf[48];
    key(k);
    if (std::isfinite(v)) {
      snprintf(buf, sizeof(buf), "%.*f", decimals, v);
      out += buf;
    } else {
      out += "null";
    }
  };
  text("name", s.name);
  num("kg", s.kg, 3);
  flag("calibrated", s.calibrated);
  flag("cat", s.cat);
  text("box_state", s.box_state);
  flag("lid_off", s.lid_off);
  flag("visit", s.visit);
  num("held", s.held, 0);
  flag("problem", s.problem);
  flag("unstable", s.unstable);
  num("cal_at", s.cal_at != 0 ? static_cast<double>(s.cal_at) : NAN, 0);
  num("drift", s.drift_g, 0);
  num("wobble", s.wobble_g, 0);
  num("wobble_max", s.wobble_max_g, 0);
  num("rssi", s.rssi, 0);
  flag("broker", s.broker);
  num("pending", s.pending, 0);
  flag("clock", s.clock);
  text("fw", s.fw);
  num("uptime", s.uptime_s, 0);
  text("reset", s.reset);
  text("cal", "/setup");
  out += '}';
  return out;
}

}  // namespace esphome::box_page

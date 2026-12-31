#pragma once
// What the setup page's requests are answered, and what it is told. Free of ESPHome, so it
// runs on the Mac (tools/setup_page_test). tools/setup_page_test/mock.py answers the same.

#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "../scale_source/capture_math.h"
#include "../litterbox/box_setup.h"

namespace esphome::setup_page {

// litterbox::MAX_CATS, without ESPHome's headers; setup_page.cpp checks that they agree.
static constexpr int CATS = 5;

struct Cat {
  std::string name;  // "": no cat in this place
  float kg = 0;
};

/** What the box knows, read on the main loop. */
struct Facts {
  float kg = NAN;  // on the scale; NAN while unknown
  litterbox::HoldAnswer answer = litterbox::HoldAnswer::OK;
  bool finishing = false;  // a finish is being carried out, and the answer is still the last one
  bool doubt = false;
  float diff_g = 0;  // what "changed" is about
  litterbox::ScaleCal cal{0, 1};
  float box_g = 0, lid_g = 0;
  Cat cats[CATS];
  bool cats_waiting = false;  // a change of the cats not stored yet
  // The steady level on the plate, in g, else NAN; and how far from it still counts as the box.
  float plate_g = NAN, plate_tol_g = 0;
};

/** The copy that requests are judged by and that /setup/state shows. */
struct State {
  Facts facts;
  uint32_t boot = 0, gen = 0, up = 0, saved = 0;
  uint8_t cells = 1;
  bool held = false, weights = false, measuring = false, has_capture = false;
  scale_source::Capture capture{};
  // Accepted, and not yet acted on by the main loop.
  uint8_t waiting = 0;  // starts and finishes
  bool measure_waiting = false, saving = false;

  bool busy() const { return this->waiting > 0 || this->facts.finishing; }
};

/** The whole text as a decimal number that a float holds. */
inline bool parse_number(const std::string &s, float *out) {
  // strtof alone takes leading blanks, hex, "inf" and "nan".
  if (s.empty() || s.find_first_not_of("0123456789.+-eE") != std::string::npos) return false;
  char *end;
  const float v = strtof(s.c_str(), &end);
  if (end != s.c_str() + s.size() || !std::isfinite(v)) return false;
  *out = v;
  return true;
}

inline bool parse_count(const std::string &s, uint32_t *out) {
  if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos) return false;
  errno = 0;
  const unsigned long long v = strtoull(s.c_str(), nullptr, 10);
  if (errno != 0 || v > UINT32_MAX) return false;
  *out = static_cast<uint32_t>(v);
  return true;
}

inline bool parse_flag(const std::string &s, bool *out) {
  if (s != "0" && s != "1") return false;
  *out = s == "1";
  return true;
}

// The status of each request: 200 = do it.

inline int check_start(const State &s) { return s.busy() ? 409 : 200; }

inline int check_measure(const State &s) { return s.held ? 200 : 409; }

inline int check_finish(const std::string &sure_s, const State &s, bool *sure) {
  if (!parse_flag(sure_s, sure)) return 400;
  return s.busy() ? 409 : 200;
}

/** `boot` and `gen`: of the box when the page measured. */
inline int check_save(const std::string &zero_s, const std::string &per_kg_s, const std::string &boot_s,
                      const std::string &gen_s, const State &s, float *zero, float *per_kg) {
  uint32_t boot, gen;
  if (!parse_number(zero_s, zero) || !parse_number(per_kg_s, per_kg) || !parse_count(boot_s, &boot) ||
      !parse_count(gen_s, &gen))
    return 400;
  if (boot != s.boot || gen != s.gen || !s.held || s.busy() || s.saving) return 409;
  return litterbox::good_calibration({*zero, *per_kg}) ? 200 : 400;
}

/** The empty box, typed or measured. Only during a hold: a deep clean ending later would overwrite it. */
inline int check_box(const std::string &g_s, const std::string &measured_s, const State &s, float *g, bool *measured) {
  if (!s.weights) return 404;
  if (!parse_number(g_s, g) || !parse_flag(measured_s, measured) || !litterbox::good_box_g(*g)) return 400;
  if (!s.held || s.busy()) return 409;
  // Measured: what is on the plate becomes the tare.
  if (*measured && !(std::fabs(s.facts.plate_g - *g) <= s.facts.plate_tol_g)) return 409;
  return 200;
}

inline int check_lid(const std::string &g_s, const State &s, float *g) {
  if (!s.weights) return 404;
  return parse_number(g_s, g) && litterbox::good_page_lid_g(*g) ? 200 : 400;
}

inline int check_cat(const std::string &slot_s, const std::string &kg_s, const State &s, int *slot, float *kg) {
  if (!s.weights) return 404;
  uint32_t n;
  if (!parse_count(slot_s, &n) || n >= CATS || !parse_number(kg_s, kg) || !litterbox::good_cat_kg(*kg)) return 400;
  *slot = static_cast<int>(n);
  return 200;
}

/** null if it isn't a number. */
inline void put_number(std::string &out, float v, const char *format = "%.9g") {
  if (!std::isfinite(v)) {
    out += "null";
    return;
  }
  char text[48];
  snprintf(text, sizeof(text), format, static_cast<double>(v));
  out += text;
}

inline void put_string(std::string &out, const char *s) {
  out += '"';
  for (; *s != '\0'; s++) {
    const auto c = static_cast<unsigned char>(*s);
    if (c < 0x20) {
      char text[8];
      snprintf(text, sizeof(text), "\\u%04x", c);
      out += text;
      continue;
    }
    if (c == '"' || c == '\\') out += '\\';
    out += static_cast<char>(c);
  }
  out += '"';
}

/** For GET /setup/state. */
inline std::string state_json(const State &s) {
  static const char *const ANSWERS[] = {"ok", "visit", "away", "lid", "moving", "changed"};
  const Facts &f = s.facts;
  const auto flag = [](bool b) { return b ? "true" : "false"; };
  std::string out = "{\"boot\":" + std::to_string(s.boot) + ",\"gen\":" + std::to_string(s.gen) +
                    ",\"up\":" + std::to_string(s.up) + ",\"cells\":" + std::to_string(s.cells) +
                    ",\"held\":" + flag(s.held) + ",\"answer\":";
  put_string(out, s.busy() ? "wait" : ANSWERS[static_cast<int>(f.answer)]);
  if (!s.busy() && f.answer == litterbox::HoldAnswer::CHANGED) {
    out += ",\"diff_g\":";
    put_number(out, f.diff_g, "%.0f");
  }
  out += ",\"capture\":";
  if (!s.has_capture) {
    out += "null";
  } else {
    const auto &c = s.capture;
    out += "{\"id\":" + std::to_string(c.id) + ",\"n\":" + std::to_string(c.n) + ",\"ok\":" + flag(c.ok) + ",\"mean\":[";
    for (int i = 0; i < s.cells; i++) {
      if (i > 0) out += ',';
      put_number(out, c.mean[i]);
    }
    out += "],\"sd\":[";
    for (int i = 0; i < s.cells; i++) {
      if (i > 0) out += ',';
      put_number(out, c.sd[i], "%.4g");
    }
    out += "]}";
  }
  out += ",\"measuring\":";
  out += flag(s.measuring || s.measure_waiting);
  out += ",\"kg\":";
  put_number(out, f.kg, "%.3f");
  out += ",\"saved\":" + std::to_string(s.saved) + ",\"doubt\":" + flag(f.doubt) + ",\"cal\":{\"zero\":";
  // Nine digits give back the same float.
  put_number(out, f.cal.zero_counts);
  out += ",\"per_kg\":";
  put_number(out, f.cal.counts_per_kg);
  out += "},\"known\":";
  out += flag(litterbox::calibrated(f.cal));
  if (s.weights) {
    out += ",\"box_g\":";
    put_number(out, f.box_g, "%.7g");
    out += ",\"lid_g\":";
    put_number(out, f.lid_g, "%.7g");
    out += ",\"cats\":[";
    bool first = true;
    for (int i = 0; i < CATS; i++) {
      if (f.cats[i].name[0] == '\0') continue;
      if (!first) out += ',';
      first = false;
      out += "{\"slot\":" + std::to_string(i) + ",\"name\":";
      put_string(out, f.cats[i].name.c_str());
      out += ",\"kg\":";
      put_number(out, f.cats[i].kg, "%.7g");
      out += '}';
    }
    out += ']';
  }
  out += '}';
  return out;
}

}  // namespace esphome::setup_page

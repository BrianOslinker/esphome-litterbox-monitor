#pragma once
// Four HX711s, one per load cell, sharing one PD_SCK line.
//
// Plain ESP-IDF, no ESPHome, so battery_power.h can read the scale before ESPHome
// has set anything up. The ESPHome sensor (quad_hx711.h) uses the same code.
//
// Why the chips are read together, and what can go wrong:
// - With one shared PD_SCK, a clock pulse goes to all four chips, so they can
//   only be clocked out together, once all four have a conversion ready.
// - Each HX711 runs on its own internal oscillator, so they drift apart in
//   phase. While we wait for the last chip, an earlier one can finish its
//   next conversion just as we clock it out. ESPHome's own HX711 driver checks
//   that DOUT is high again after the 25th pulse; this does the same per chip
//   and reports the ones that weren't (`late`). The caller discards the whole
//   sample then. A chip with a loose DOUT wire fails the same check.
// - A power-down (PD_SCK high > 60 us) and power-up restarts all four at the
//   same moment, so right after power-up (the battery box's wake checks) they are in step.
// If the bench shows many late samples, the fallback is one PD_SCK per chip.

#include <cstdint>

#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"

namespace quadhx {

static const int CH = 4;
static const uint8_t ALL = (1u << CH) - 1u;

struct Pins {
  gpio_num_t sck;
  gpio_num_t dout[CH];
};

enum class Read : uint8_t { OK = 0, NOT_READY = 1, LATE = 2 };

/** PD_SCK as an output at `sck_high` (high = powered down), the DOUTs as inputs. */
inline void configure(const Pins &p, bool sck_high) {
  gpio_set_level(p.sck, sck_high ? 1 : 0);
  gpio_config_t out = {};
  out.pin_bit_mask = 1ULL << p.sck;
  out.mode = GPIO_MODE_OUTPUT;
  gpio_config(&out);
  gpio_set_level(p.sck, sck_high ? 1 : 0);
  gpio_config_t in = {};
  for (int c = 0; c < CH; c++) in.pin_bit_mask |= 1ULL << p.dout[c];
  in.mode = GPIO_MODE_INPUT;
  gpio_config(&in);
}

/** Bit c set when chip c has a conversion ready (DOUT low). */
inline uint8_t ready_mask(const Pins &p) {
  uint8_t m = 0;
  for (int c = 0; c < CH; c++)
    if (!gpio_get_level(p.dout[c])) m |= 1u << c;
  return m;
}

/**
 * Clock all four out at once: 24 data bits, then a 25th pulse (channel A,
 * gain 128 for the next conversion). All four must be ready. `late` gets the
 * chips whose DOUT was not high after the 25th pulse; then the result is LATE
 * and `out` must not be used.
 */
inline Read read(const Pins &p, int32_t out[CH], uint8_t *late = nullptr) {
  if (ready_mask(p) != ALL) return Read::NOT_READY;
  uint32_t d[CH] = {0, 0, 0, 0};
  uint8_t after = 0;
  // PD_SCK high for over 60 us powers the chips down, and the shorter the read
  // the smaller the window for a conversion to finish inside it: no interrupts.
  static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
  portENTER_CRITICAL(&mux);
  for (int bit = 0; bit < 24; bit++) {
    gpio_set_level(p.sck, 1);
    esp_rom_delay_us(1);
    for (int c = 0; c < CH; c++) d[c] = (d[c] << 1) | (gpio_get_level(p.dout[c]) ? 1u : 0u);
    gpio_set_level(p.sck, 0);
    esp_rom_delay_us(1);
  }
  gpio_set_level(p.sck, 1);
  esp_rom_delay_us(1);
  gpio_set_level(p.sck, 0);
  esp_rom_delay_us(1);
  for (int c = 0; c < CH; c++)
    if (!gpio_get_level(p.dout[c])) after |= 1u << c;
  portEXIT_CRITICAL(&mux);
  if (late != nullptr) *late = after;
  if (after) return Read::LATE;
  for (int c = 0; c < CH; c++) {
    if (d[c] & 0x800000u) d[c] |= 0xFF000000u;  // 24-bit two's complement
    out[c] = static_cast<int32_t>(d[c]);
  }
  return Read::OK;
}

/**
 * The scale reading in counts: each cell's counts times its trim. Trims come
 * from tools/quad_cal_fit.py and average 1, so the result is on the same kind
 * of scale as one paralleled HX711 (times four), and the usual two-point
 * calibration (tare, known weight) turns it into kilograms.
 */
inline float weighted(const int32_t c[CH], const float trim[CH]) {
  double s = 0.0;
  for (int i = 0; i < CH; i++) s += static_cast<double>(c[i]) * trim[i];
  return static_cast<float>(s);
}

inline void power_down(const Pins &p) { gpio_set_level(p.sck, 1); }  // off once held > 60 us
inline void power_up(const Pins &p) { gpio_set_level(p.sck, 0); }

}  // namespace quadhx

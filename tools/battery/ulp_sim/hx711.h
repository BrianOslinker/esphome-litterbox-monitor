#pragma once
// Four HX711s on one PD_SCK, from Avia's datasheet (Fig. 2 and 3 and the table
// under them, "Key electrical characteristics"). Time is in ULP cycles.
//
//  DOUT falls when a conversion is ready; T1 0.1 us from there to PD_SCK rising;
//  T2 a bit is valid 0.1 us after PD_SCK rises; T3 PD_SCK high 0.2 to 50 us;
//  T4 low at least 0.2 us; MSB first, 25 pulses for channel A at gain 128, the
//  25th returns DOUT to high; over 60 us high powers down; low again resets.
//  Settling 400 ms at 10 readings a second, 50 ms at 80.
//
// Not in the datasheet, so assumed: a conversion that ends during a read shows
// as DOUT low right after the 25th pulse, and (Hx::garble) may change the bits
// still to come; one that isn't read is replaced by the next.

#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>

struct Hx {
  static constexpr double US = 17.5;
  struct Chip {
    int64_t ready_at = 0;
    double pace = 1;      // its own oscillator
    int32_t data = 0;
    int k = 0;            // conversions since power-up
    bool pending = false; // another one ended during the read
    int64_t next_at = 0;  // when the one after ready_at ends, if not a period later
  };
  enum Stuck { FINE, HIGH, LOW };
  Chip chip[4];
  uint8_t pin[4] = {1, 9, 7, 8};
  Stuck stuck[4] = {FINE, FINE, FINE, FINE};
  bool sps80 = false, garble = false;
  std::function<int32_t(int n, int k, int cell)> sample;  // power-up n (from 1), its k-th conversion
  std::function<int(int n, int read, int cell)> late;     // ends at this pulse (1 to 25) of the read; 0 = not
  bool on = false;
  int sck = 1, pulses = 0, reads = 0, powerups = 0;
  int64_t edge = -1000000;
  // Measured
  int64_t max_high = 0, min_high = INT64_MAX, min_low = INT64_MAX, min_t1 = INT64_MAX, total_reads = 0;
  std::string wrong;  // the first thing the datasheet doesn't allow

  int64_t next(int c) const { return chip[c].next_at ? chip[c].next_at : chip[c].ready_at + period(c); }
  int64_t period(int c) const { return (int64_t) ((sps80 ? 12500 : 100000) * US * chip[c].pace); }
  void bad(const std::string &w) { if (wrong.empty()) wrong = w; }

  /** Bring everything up to the time t. */
  void advance(int64_t t) {
    if (sck && on && t - edge > 60 * US) {
      on = false;
      // Its rising edge may look like a first pulse: that is how one powers them down.
      if (pulses > 1) bad("powered down in the middle of a read: PD_SCK high for over 60 us");
      pulses = 0;
    }
    if (!on) return;
    for (int c = 0; c < 4; c++)
      while (t >= next(c)) {  // it ends, unread
        chip[c].ready_at = next(c);
        chip[c].next_at = 0;
        chip[c].k++;
        if (pulses) chip[c].pending = true;
        if (!pulses || garble) chip[c].data = sample(powerups, chip[c].k, c);
      }
  }
  void set_sck(int64_t t, int level) {
    advance(t);
    if (level == sck) return;
    if (level) {
      if (on) {
        if (pulses) min_low = std::min(min_low, t - edge);
        else {
          int64_t newest = 0;
          for (int c = 0; c < 4; c++) {
            if (stuck[c] != FINE) continue;
            if (t < chip[c].ready_at) idle_pulse = true;
            newest = std::max(newest, chip[c].ready_at);
          }
          if (!idle_pulse) min_t1 = std::min(min_t1, t - newest);
        }
        if (!idle_pulse) pulses++;
        if (pulses > 25) bad("a 26th pulse: channel B");
        if (late && pulses)
          for (int c = 0; c < 4; c++)
            if (late(powerups, reads + 1, c) == pulses) {
              // Ends early, and the ones after it when they would have.
              chip[c].next_at = next(c) + period(c);
              chip[c].ready_at = t;
              chip[c].pending = true;
              chip[c].k++;
              if (garble) chip[c].data = sample(powerups, chip[c].k, c);
            }
      }
    } else if (!on) {
      on = true;
      pulses = reads = 0;
      idle_pulse = false;
      powerups++;
      for (int c = 0; c < 4; c++) {
        chip[c].ready_at = t + (int64_t) ((sps80 ? 50000 : 400000) * US * chip[c].pace);
        chip[c].next_at = 0;
        chip[c].k = 0;
        chip[c].pending = false;
        chip[c].data = sample(powerups, 0, c);
      }
    } else if (idle_pulse) {
      bad("PD_SCK pulse with no conversion ready");
      idle_pulse = false;
    } else {
      max_high = std::max(max_high, t - edge);
      min_high = std::min(min_high, t - edge);
      if (pulses == 25) {
        pulses = 0;
        reads++;
        total_reads++;
        for (int c = 0; c < 4; c++) {
          if (chip[c].pending) {  // that one can be read at once
            chip[c].data = sample(powerups, chip[c].k, c);
          } else {
            chip[c].ready_at = next(c);
            chip[c].next_at = 0;
            chip[c].k++;
            chip[c].data = sample(powerups, chip[c].k, c);
          }
          chip[c].pending = false;
        }
      }
    }
    sck = level;
    edge = t;
  }
  int dout(int64_t t, int c) {
    if (stuck[c] != FINE) return stuck[c] == HIGH;
    if (!on) return 1;
    if (!pulses) return t < chip[c].ready_at;
    // The bit of the last rising edge; before T2 is up, still the one before it.
    const int bit = pulses - (sck && t - edge < 0.1 * US);
    if (bit > 24) return 1;
    return bit < 1 ? 0 : chip[c].data >> (24 - bit) & 1;
  }
  uint32_t inputs(int64_t t) {
    advance(t);
    uint32_t in = 0;
    for (int c = 0; c < 4; c++) in |= (uint32_t) dout(t, c) << pin[c];
    return in;
  }
  /** Cycles for which no DOUT changes if PD_SCK doesn't either. */
  int64_t quiet(int64_t t) {
    if (!on) return INT64_MAX / 4;
    if (pulses || sck) return 0;
    int64_t q = INT64_MAX / 4;
    for (int c = 0; c < 4; c++) q = std::min(q, t < chip[c].ready_at ? chip[c].ready_at - t : next(c) - t);
    return std::max<int64_t>(q - 1, 0);
  }

 private:
  bool idle_pulse = false;
};

#pragma once
// ulp_test.cpp's world: ESP-IDF calls, the pads of the pins in use, four HX711s
// and the clocks, detailed enough to see PD_SCK on the wire while the pins
// change hands between the main CPU, deep sleep and the ULP.
#include <cassert>
#include <csetjmp>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>

typedef int gpio_num_t;
typedef int esp_err_t;
#define ESP_OK 0
#define GPIO_NUM_NC (-1)
#define GPIO_MODE_OUTPUT 1
#define GPIO_MODE_INPUT 2
#define RTC_GPIO_MODE_INPUT_ONLY 0
#define RTC_GPIO_MODE_OUTPUT_ONLY 1
#define RTC_GPIO_OUT_DATA_W1TS_S 10
struct gpio_config_t { uint64_t pin_bit_mask; int mode; int pull_up_en; int pull_down_en; int intr_type; };
typedef int esp_sleep_wakeup_cause_t;
#define ESP_SLEEP_WAKEUP_UNDEFINED 0
#define ESP_SLEEP_WAKEUP_EXT1 3
#define ESP_SLEEP_WAKEUP_TIMER 4
#define ESP_SLEEP_WAKEUP_ULP 6
#define ESP_SLEEP_WAKEUP_COCPU_TRAP_TRIG 11
#define ESP_PD_DOMAIN_RTC_PERIPH 0
#define ESP_PD_OPTION_ON 1
#define ESP_EXT1_WAKEUP_ANY_LOW 0
#define RTC_DATA_ATTR
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x)
#define portEXIT_CRITICAL(x)
#define pdMS_TO_TICKS(x) (x)
#define ESP_LOGI(tag, fmt, ...) ((void) 0)

// The reset cause and what the last sleep was set up for.
struct Sim {
  int64_t ns = 0;       // the time
  int64_t boot_ns = 0;  // when this boot started (esp_timer)
  bool sps80 = false;   // RATE is wired up
  bool sleeping = false;
  int cause = 0;
  jmp_buf slept;
  uint64_t timer_us = 0;
  bool rtc_periph = false, ulp_wakes = false;
  // The ULP's timer, and when the main CPU's start cuts it off.
  bool ulp_timer = false, ulp_loaded = false, ulp_dead = false;
  // After a crash it doesn't start again until it is reset.
  bool ulp_stuck = false;
  int ulp_resets = 0;
  int64_t ulp_reset_ns = -1000000;
  uint32_t ulp_period_us = 0;
  int64_t cut_ns = INT64_MAX, main_awake_from = INT64_MAX;
  bool wake_asked = false;
  // The scale: total counts at a time, for the n-th power-up and its k-th conversion.
  std::function<double(int n, int k)> counts;
  std::function<bool(int n, int cell)> dead;     // a cell that never answers
  std::function<bool(int n, int read)> late;     // a conversion ends within this read
  // After a late one the chip carries on from there, so that its next ones end
  // close to the next reads too. False: only those that `late` names are late.
  bool late_stays = true;
  int powerups = 0;
};
inline Sim g;
struct Cut {};  // thrown out of the ULP program when the main CPU stops it

// ------------------------------------------------------------------ pads

struct Pad {
  int dig_out = 0, dig_en = 0;  // lost in deep sleep
  int rtc_out = 0, rtc_en = 0, rtc_mux = 0, hold = 0;
  int level = -1;  // on the wire; -1 = nobody drives it
};
inline Pad g_pad[22];
static const int SCK = 2, RATE = 4;
static const int DOUT[4] = {1, 9, 7, 8};
inline const float g_trim[4] = {1.1013f, 0.9027f, 0.9989f, 1.0041f};

// ------------------------------------------------------------------ chips

struct Chip {
  int64_t ready_at = 0;
  int32_t data = 0;
  int k = 0;  // conversions since power-up
  int bit = -1;  // pulses since the read began; -1 = not reading
  int64_t early_ns = 0;  // to add to the next conversion's end (late_stays)
};
inline Chip g_chip[4];
inline int64_t g_sck_since = 0;
inline bool g_off = true;
inline int g_read_n = 0;       // reads since power-up
inline int64_t g_max_high_ns;  // longest PD_SCK pulse of a read
inline int64_t g_min_high_ns, g_min_low_ns;

inline int64_t period_ns(int c) { return (int64_t) ((g_pad[RATE].level == 1 && g.sps80 ? 12.5e6 : 100e6) * (1 + 0.004 * c)); }
inline void load(int c) {
  Chip &h = g_chip[c];
  const double total = g.counts(g.powerups, h.k);
  double v = total / 4 / g_trim[c];
  h.data = v > 8388607 ? 8388607 : v < -8388608 ? -8388608 : (int32_t) llround(v);
}
inline bool dead(int c) { return g.dead && g.dead(g.powerups, c); }
/** Off once PD_SCK has been high for 60 us. */
inline void settle() {
  if (g_pad[SCK].level == 1 && g.ns - g_sck_since > 60000) g_off = true;
}
inline void sck_changed(int level) {
  if (level == 1) {
    if (!g_off) {
      for (Chip &h : g_chip) {
        if (h.bit < 0) h.bit = 0;
        h.bit++;
      }
      if (g_chip[0].bit > 1) {
        const int64_t low = g.ns - g_sck_since;
        if (low < g_min_low_ns) g_min_low_ns = low;
      }
    }
  } else if (level == 0) {
    if (g.ns - g_sck_since > 60000 || g_off) {  // power-up
      g_off = false;
      g_read_n = 0;
      g.powerups++;
      const int64_t t = (g_pad[RATE].level == 1 && g.sps80) ? 50000000 : 400000000;
      for (int c = 0; c < 4; c++) g_chip[c] = {g.ns + t + c * 40000, 0, 0, -1, 0};
    } else {
      const int64_t high = g.ns - g_sck_since;
      if (high > g_max_high_ns) g_max_high_ns = high;
      if (high < g_min_high_ns) g_min_high_ns = high;
      if (g_chip[0].bit >= 25) {
        assert(g_chip[0].bit == 25);
        g_read_n++;
        const bool late = g.late && g.late(g.powerups, g_read_n);
        for (int c = 0; c < 4; c++) {
          g_chip[c].bit = -1;
          g_chip[c].k++;
          const int64_t due = g_chip[c].ready_at + g_chip[c].early_ns + period_ns(c);
          g_chip[c].early_ns = 0;
          if (c == 2 && late) {
            g_chip[c].ready_at = g.ns;
            if (!g.late_stays) g_chip[c].early_ns = due - g.ns - period_ns(c);
          } else {
            g_chip[c].ready_at = due < g.ns ? g.ns + period_ns(c) : due;
          }
        }
      }
    }
  }
  g_sck_since = g.ns;
}
inline int dout(int c) {
  settle();
  Chip &h = g_chip[c];
  if (g_off || dead(c)) return 1;
  if (h.bit < 0) {
    if (g.ns < h.ready_at) return 1;
    load(c);
    return 0;
  }
  if (h.bit > 24) return 1;
  return h.bit == 0 ? 0 : (h.data >> (24 - h.bit)) & 1;
}

// ------------------------------------------------------------------ who drives a pad

inline void drive(int p) {
  Pad &d = g_pad[p];
  if (d.hold) return;
  int level = d.rtc_mux ? (d.rtc_en ? d.rtc_out : -1) : (d.dig_en ? d.dig_out : -1);
  if (p == SCK && level != d.level) {
    settle();
    d.level = level;
    if (level < 0) printf("PD_SCK floats\n");
    assert(level >= 0);
    sck_changed(level);
  }
  d.level = level;
}
inline void deep_sleep_pads() {
  for (int p = 0; p < 22; p++) {
    g_pad[p].dig_out = g_pad[p].dig_en = 0;
    drive(p);
  }
}

// ------------------------------------------------------------------ ESP-IDF

inline int64_t esp_timer_get_time() { return (g.ns - g.boot_ns) / 1000; }
// About 136 kHz, and what ESP-IDF makes of it (RTC_CLK_CAL_FRACT = 19).
static const uint32_t CAL = 3855059;
inline uint64_t rtc_time_get() { return (uint64_t) ((__int128) g.ns * (1 << 19) / 1000 / CAL); }
inline uint32_t esp_clk_slowclk_cal_get() { return CAL; }
inline uint64_t rtc_time_slowclk_to_us(uint64_t t, uint32_t cal) { return (uint64_t) ((unsigned __int128) t * cal >> 19); }
inline uint64_t rtc_time_us_to_slowclk(uint64_t us, uint32_t cal) { return (uint64_t) (((unsigned __int128) us << 19) / cal); }
inline uint64_t esp_clk_rtc_time() { return g.ns / 1000; }

inline void gpio_set_level(gpio_num_t p, int v) { g.ns += 100; g_pad[p].dig_out = v; drive(p); }
inline int cell_of(gpio_num_t p) { for (int c = 0; c < 4; c++) if (DOUT[c] == p) return c; return -1; }
inline int gpio_get_level(gpio_num_t p) { g.ns += 100; assert(!g_pad[p].rtc_mux); return dout(cell_of(p)); }
inline void rtc_gpio_init(gpio_num_t p) { g_pad[p].rtc_mux = 1; drive(p); }
inline void rtc_gpio_deinit(gpio_num_t p) { g_pad[p].rtc_mux = 0; drive(p); g_pad[p].rtc_en = 0; }
inline void rtc_gpio_set_level(gpio_num_t p, int v) { g_pad[p].rtc_out = v; drive(p); }
inline void rtc_gpio_set_direction(gpio_num_t p, int m) { g_pad[p].rtc_en = m == RTC_GPIO_MODE_OUTPUT_ONLY; drive(p); }
inline void rtc_gpio_pullup_en(gpio_num_t) {}
inline void rtc_gpio_pullup_dis(gpio_num_t) {}
inline void rtc_gpio_pulldown_dis(gpio_num_t) {}
inline void gpio_config(const gpio_config_t *c) {
  for (int p = 0; p < 22; p++)
    if (c->pin_bit_mask >> p & 1) {
      g_pad[p].dig_en = c->mode == GPIO_MODE_OUTPUT;
      rtc_gpio_deinit(p);  // so does ESP-IDF's
    }
}
inline void gpio_hold_en(gpio_num_t p) { g_pad[p].hold = 1; }
inline void gpio_hold_dis(gpio_num_t p) { g_pad[p].hold = 0; drive(p); }
inline void esp_rom_delay_us(int us) { g.ns += us * 1000LL; }
inline void vTaskDelay(int ms) { g.ns += ms * 1000000LL; }

inline esp_sleep_wakeup_cause_t esp_sleep_get_wakeup_cause() { return g.cause; }
inline void esp_sleep_pd_config(int, int) { g.rtc_periph = true; }
inline void esp_sleep_enable_ext1_wakeup_io(uint64_t, int) {}
inline void esp_sleep_enable_timer_wakeup(uint64_t us) { g.timer_us = us; }
inline esp_err_t esp_sleep_enable_ulp_wakeup() { g.ulp_wakes = true; return ESP_OK; }
[[noreturn]] inline void esp_deep_sleep_start() { longjmp(g.slept, 1); }

esp_err_t ulp_riscv_load_binary(const uint8_t *bin, size_t len);
inline esp_err_t ulp_set_wakeup_period(size_t, uint32_t us) { g.ulp_period_us = us; return ESP_OK; }
inline esp_err_t ulp_riscv_run() { assert(g.ulp_loaded); g.ulp_timer = true; return ESP_OK; }
inline void ulp_riscv_timer_stop() { g.ulp_timer = false; }
inline void ulp_riscv_halt() { g.ulp_timer = false; }
/** Only after a crash, and with the program stopped. */
inline void ulp_riscv_reset() {
  assert(g.cause == ESP_SLEEP_WAKEUP_COCPU_TRAP_TRIG && !g.ulp_timer);
  g.ulp_stuck = false;
  g.ulp_resets++;
  g.ulp_reset_ns = g.ns;
}

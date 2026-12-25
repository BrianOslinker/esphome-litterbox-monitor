#pragma once
#ifdef CONFIG_ULP_COPROC_TYPE_RISCV
#include "../ulp_sim.h"  // ulp_test.cpp: pins, chips, time and sleep in more detail
#else
#include <cstdint>
#include <csetjmp>
#include <cmath>
#include <cstdio>
typedef int gpio_num_t;
#define GPIO_NUM_NC (-1)
#define GPIO_MODE_OUTPUT 1
#define GPIO_MODE_INPUT 2
struct gpio_config_t { uint64_t pin_bit_mask; int mode; int pull_up_en; int pull_down_en; int intr_type; };
typedef int esp_sleep_wakeup_cause_t;
#define ESP_SLEEP_WAKEUP_UNDEFINED 0
#define ESP_SLEEP_WAKEUP_TIMER 4
#define ESP_PD_DOMAIN_RTC_PERIPH 0
#define ESP_PD_OPTION_ON 1
#define ESP_EXT1_WAKEUP_ANY_LOW 0
#define RTC_DATA_ATTR
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x)
#define portEXIT_CRITICAL(x)
#define pdMS_TO_TICKS(x) (x)
#define ESP_LOGI(tag, fmt, ...) printf("[I][%s] " fmt "\n", tag, ##__VA_ARGS__)
// --- simulation hooks
extern int64_t g_now_us; extern float g_weight_counts; extern int g_sck, g_bit, g_reading; extern uint32_t g_data;
extern float g_seq[8]; extern int g_seq_n, g_seq_i; extern bool g_dead;
extern int g_cause; extern jmp_buf g_sleep_jmp; extern uint64_t g_sleep_us;
inline int64_t esp_timer_get_time() { return g_now_us; }
inline uint64_t rtc_time_get() { return (uint64_t) (g_now_us / 7); }  // ~150 kHz-ish tick
// The slow clock is measured again at every boot. ESP-IDF's own time adds up what
// has passed at each calibration (esp_clk.c, esp_rtc_get_time_us()).
extern uint32_t g_cal; extern uint64_t g_rtc_us, g_rtc_ticks;
inline uint32_t esp_clk_slowclk_cal_get() { return g_cal; }
inline uint64_t esp_clk_rtc_time() {
  const uint64_t ticks = rtc_time_get();
  g_rtc_us += (ticks - g_rtc_ticks) * g_cal;
  g_rtc_ticks = ticks;
  return g_rtc_us;
}
inline void recalibrate(uint32_t cal) { esp_clk_rtc_time(); g_cal = cal; }
inline uint64_t rtc_time_slowclk_to_us(uint64_t t, uint32_t cal) { return t * cal; }
inline uint64_t rtc_time_us_to_slowclk(uint64_t us, uint32_t cal) { return us / cal; }
// Four fake HX711s: DOUT on GPIO 1, 3, 7, 8, shared PD_SCK on GPIO 2. Each
// holds g_weight_counts / 4 / its trim, so the trimmed sum is g_weight_counts.
// State: 0 idle (next query starts a sample), 1 shifting, 2 read (DOUT high
// until the next vTaskDelay). g_late_n: that many reads leave cell 3's DOUT
// low afterwards (a conversion finished mid-read).
static const int FAKE_DOUT[4] = {1, 3, 7, 8};
static const float FAKE_TRIM[4] = {1.1f, 0.9f, 1.0f, 1.0f};
inline int fake_chip(gpio_num_t p) { for (int c = 0; c < 4; c++) if (FAKE_DOUT[c] == p) return c; return -1; }
extern int g_state; extern uint32_t g_cdata[4]; extern int g_late_n;
inline void gpio_set_level(gpio_num_t p, int v) {
  if (p == 2) { if (v && !g_sck && g_state == 1) g_bit++; g_sck = v; }
}
inline int gpio_get_level(gpio_num_t p) {
  int c = fake_chip(p);
  if (c < 0) return 1;
  if (g_dead) { g_now_us += 1000; return 1; }
  if (g_state == 1 && g_bit >= 25) {
    g_state = 2;
    if (g_late_n > 0) { g_late_n--; g_state = 3; }  // cell 3 low after the read
  }
  if (g_state == 3) return c == 2 ? 0 : 1;
  if (g_state == 2) return 1;
  if (g_state == 0) {
    float w = g_seq_i < g_seq_n ? g_seq[g_seq_i++] : g_weight_counts;
    for (int k = 0; k < 4; k++) g_cdata[k] = ((uint32_t)(int32_t) lroundf(w / 4 / FAKE_TRIM[k])) & 0xFFFFFF;
    g_state = 1; g_bit = 0; g_now_us += 12500;
  }
  if (g_bit < 1) return 0;
  return (g_cdata[c] >> (24 - g_bit)) & 1;
}
inline void gpio_config(const gpio_config_t *) {}
inline void gpio_hold_en(gpio_num_t) {}
inline void gpio_hold_dis(gpio_num_t) {}
inline void rtc_gpio_deinit(gpio_num_t) {}
inline void rtc_gpio_pullup_en(gpio_num_t) {}
inline void rtc_gpio_pulldown_dis(gpio_num_t) {}
inline void esp_rom_delay_us(int) {}
inline void vTaskDelay(int t) { g_now_us += t * 1000; if (g_state >= 2) g_state = 0; }
inline esp_sleep_wakeup_cause_t esp_sleep_get_wakeup_cause() { return g_cause; }
inline void esp_sleep_pd_config(int, int) {}
inline void esp_sleep_enable_ext1_wakeup_io(uint64_t, int) {}
inline void esp_sleep_enable_timer_wakeup(uint64_t us) { g_sleep_us = us; }
[[noreturn]] inline void esp_deep_sleep_start() { longjmp(g_sleep_jmp, 1); }
#endif  // CONFIG_ULP_COPROC_TYPE_RISCV
#define DRAM_ATTR
#define IRAM_ATTR

#pragma once
#include <cstdint>
#include <csetjmp>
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
inline uint32_t esp_clk_slowclk_cal_get() { return 7; }
inline uint64_t rtc_time_slowclk_to_us(uint64_t t, uint32_t cal) { return t * cal; }
inline uint64_t rtc_time_us_to_slowclk(uint64_t us, uint32_t cal) { return us / cal; }
inline void gpio_set_level(gpio_num_t p, int v) {
  if (p == 2) { if (v && !g_sck && g_reading) { g_bit++; } g_sck = v; }
}
inline int gpio_get_level(gpio_num_t p) {
  if (p != 1) return 1;
  if (g_reading && g_bit >= 25) g_reading = 0;
  if (g_dead) { g_now_us += 1000; return 1; }
  if (!g_reading) { float w = g_seq_i < g_seq_n ? g_seq[g_seq_i++] : g_weight_counts; g_reading = 1; g_bit = 0; g_data = ((uint32_t)(int32_t) w) & 0xFFFFFF; g_now_us += 12500; return 0; }
  if (g_bit < 1) return 0;
  return (g_data >> (24 - g_bit)) & 1;
}
inline void gpio_config(const gpio_config_t *) {}
inline void gpio_hold_en(gpio_num_t) {}
inline void gpio_hold_dis(gpio_num_t) {}
inline void rtc_gpio_deinit(gpio_num_t) {}
inline void rtc_gpio_pullup_en(gpio_num_t) {}
inline void rtc_gpio_pulldown_dis(gpio_num_t) {}
inline void esp_rom_delay_us(int) {}
inline void vTaskDelay(int t) { g_now_us += t * 1000; }
inline esp_sleep_wakeup_cause_t esp_sleep_get_wakeup_cause() { return g_cause; }
inline void esp_sleep_pd_config(int, int) {}
inline void esp_sleep_enable_ext1_wakeup_io(uint64_t, int) {}
inline void esp_sleep_enable_timer_wakeup(uint64_t us) { g_sleep_us = us; }
[[noreturn]] inline void esp_deep_sleep_start() { longjmp(g_sleep_jmp, 1); }

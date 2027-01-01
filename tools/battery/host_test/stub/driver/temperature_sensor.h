#pragma once
// A model of ESP-IDF 6.1.1's driver on the S3: the order it insists on, and that
// only uninstalling takes the power away, not disabling.
#include <cstdint>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_INVALID_STATE 0x103
struct temperature_sensor_config_t { int range_min, range_max; };
#define TEMPERATURE_SENSOR_CONFIG_DEFAULT(min, max) {min, max}
struct FakeTempSensor { bool enabled; };
typedef FakeTempSensor *temperature_sensor_handle_t;
extern FakeTempSensor g_ts;
extern int g_ts_power;    // times installed and not uninstalled; above 0 = powered
extern float g_ts_c;
enum TsFail { TS_NONE, TS_INSTALL, TS_ENABLE, TS_READ, TS_DISABLE };
extern TsFail g_ts_fail;
inline esp_err_t temperature_sensor_install(const temperature_sensor_config_t *, temperature_sensor_handle_t *out) {
  if (g_ts_power > 0) return ESP_ERR_INVALID_STATE;
  if (g_ts_fail == TS_INSTALL) return ESP_FAIL;
  g_ts = {false};
  g_ts_power++;
  *out = &g_ts;
  return ESP_OK;
}
inline esp_err_t temperature_sensor_enable(temperature_sensor_handle_t t) {
  if (t->enabled) return ESP_ERR_INVALID_STATE;
  if (g_ts_fail == TS_ENABLE) return ESP_FAIL;
  t->enabled = true;
  return ESP_OK;
}
inline esp_err_t temperature_sensor_get_celsius(temperature_sensor_handle_t t, float *out) {
  if (!t->enabled) return ESP_ERR_INVALID_STATE;
  *out = g_ts_c;  // the real one fills it in even when it fails for being out of range
  return g_ts_fail == TS_READ ? ESP_FAIL : ESP_OK;
}
inline esp_err_t temperature_sensor_disable(temperature_sensor_handle_t t) {
  if (!t->enabled) return ESP_ERR_INVALID_STATE;
  t->enabled = false;  // also when stopping the clock fails
  return g_ts_fail == TS_DISABLE ? ESP_FAIL : ESP_OK;
}
inline esp_err_t temperature_sensor_uninstall(temperature_sensor_handle_t t) {
  if (t->enabled) return ESP_ERR_INVALID_STATE;
  g_ts_power--;
  return ESP_OK;
}

#pragma once
// The ESP32-S3's own temperature sensor, read once.
//
// Not ESPHome's internal_temperature: that leaves the sensor powered, also through
// deep sleep, where enter_sleep() and the ULP keep its power domain on.

#include <cmath>

#include "driver/temperature_sensor.h"

namespace battery {

/** °C, in steps of 1 degree; NAN if it can't be read. Leaves the sensor off. */
inline float read_chip_temp() {
  // The driver's most accurate range.
  temperature_sensor_config_t range = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
  temperature_sensor_handle_t sensor = nullptr;
  if (temperature_sensor_install(&range, &sensor) != ESP_OK) return NAN;
  float c = NAN;
  if (temperature_sensor_enable(sensor) == ESP_OK) {
    if (temperature_sensor_get_celsius(sensor, &c) != ESP_OK) c = NAN;
    temperature_sensor_disable(sensor);
  }
  // Takes the power away; disabling alone doesn't.
  temperature_sensor_uninstall(sensor);
  return c;
}

}  // namespace battery

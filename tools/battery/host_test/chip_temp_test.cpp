#include "chip_temp.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>
FakeTempSensor g_ts; int g_ts_power; float g_ts_c; TsFail g_ts_fail;
int main() {
  g_ts_c = 19;
  assert(battery::read_chip_temp() == 19);
  assert(g_ts_power == 0);  // powered in deep sleep otherwise
  g_ts_c = 21;
  assert(battery::read_chip_temp() == 21 && g_ts_power == 0);  // and again in the same wake
  for (TsFail f : {TS_INSTALL, TS_ENABLE, TS_READ}) {
    g_ts_fail = f;
    assert(std::isnan(battery::read_chip_temp()) && g_ts_power == 0);
  }
  g_ts_fail = TS_DISABLE;
  assert(battery::read_chip_temp() == 21 && g_ts_power == 0);
  printf("ALL OK\n");
}

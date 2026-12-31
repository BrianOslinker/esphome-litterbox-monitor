// What /status/state answers, field by field. Made-up values.
#undef NDEBUG
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>

#include "components/box_page/status_json.h"
using namespace esphome::box_page;

int main() {
  Status s;
  s.name = "Mains Litter Box", s.fw = "0123abcd", s.wobble_max_g = 100;
  assert(status_json(s) ==
         "{\"name\":\"Mains Litter Box\",\"kg\":null,\"calibrated\":false,\"cat\":false,\"box_state\":null,\"lid_off\":false,"
         "\"visit\":false,\"held\":0,\"problem\":false,\"unstable\":false,\"cal_at\":null,\"drift\":null,\"wobble\":null,"
         "\"wobble_max\":100,\"rssi\":null,\"broker\":false,\"pending\":0,\"clock\":false,\"fw\":\"0123abcd\",\"uptime\":0,"
         "\"reset\":null,\"cal\":\"/setup\"}");
  s.kg = 5.4321f, s.cal_at = 1798000000u, s.rssi = -61, s.held = 2, s.pending = 3, s.uptime_s = 90;
  s.calibrated = s.cat = s.lid_off = s.visit = s.problem = s.unstable = s.broker = s.clock = true;
  s.box_state = "lifted", s.drift_g = -12.4f, s.wobble_g = 7.6f, s.reset = "a \"b\" \\ c\n";
  assert(status_json(s) ==
         "{\"name\":\"Mains Litter Box\",\"kg\":5.432,\"calibrated\":true,\"cat\":true,\"box_state\":\"lifted\",\"lid_off\":true,"
         "\"visit\":true,\"held\":2,\"problem\":true,\"unstable\":true,\"cal_at\":1798000000,\"drift\":-12,\"wobble\":8,"
         "\"wobble_max\":100,\"rssi\":-61,\"broker\":true,\"pending\":3,\"clock\":true,\"fw\":\"0123abcd\",\"uptime\":90,"
         "\"reset\":\"a \\\"b\\\" \\\\ c \",\"cal\":\"/setup\"}");
  puts("ALL OK");
}

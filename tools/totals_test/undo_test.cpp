// The rules in undo.h, without a box.
#include "../../components/litterbox/undo.h"

#include <cstdio>

using namespace esphome::litterbox;

static int failed = 0, count = 0;
#define CHECK(what) \
  do { \
    count++; \
    if (!(what)) { \
      failed++; \
      printf("  FAIL line %d: %s\n", __LINE__, #what); \
    } \
  } while (0)
static bool near(float a, float b) { return std::fabs(a - b) < 1e-4f; }
static constexpr uint32_t MIN = 60000, HOUR = 60 * MIN;

static void since() {
  for (uint32_t start : {0u, 4u, 5u}) {
    Since time(1000);
    CHECK(!time.on());
    time.start(start);
    CHECK(time.running(start));  // in the same millisecond
    CHECK(time.running(start + 999));
    CHECK(!time.running(start + 1000) && !time.on());
  }
}

static void low_hold() {
  LowHold low;
  CHECK(!low.held(0) && near(low.sunk_kg(1.0f), 0));
  low.sink(5.0f, 0);  // millis() 0 still counts as started
  CHECK(low.held(1));
  low.sink(4.5f, 20 * MIN);  // the second keeps the first zero and restarts the time
  CHECK(low.held(49 * MIN) && near(low.sunk_kg(4.0f), 1.0f));
  CHECK(!low.held(51 * MIN) && near(low.sunk_kg(4.0f), 0));
  low.sink(3.0f, 60 * MIN);
  CHECK(near(low.sunk_kg(2.5f), 0.5f));
  uint32_t late = 0xFFFFFFF0u;  // over the end of millis()
  low.clear();
  low.sink(3.0f, late);
  CHECK(low.held(late + 100) && !low.held(late + 31 * MIN));
}

static void refill() {
  RefillUndo r;
  CHECK(!r.active(5) && !r.came_off(1000));
  r.refilled(1000, 2.0f, 400, 0);
  CHECK(r.active(HOUR) && !r.active(2 * HOUR + 1));
  r.refilled(1000, 2.0f, 400, 0);
  CHECK(!r.came_off(949) && r.came_off(951) && r.only_that(1049) && !r.only_that(1051) && r.came_off(1051));
  CHECK(std::isnan(r.full_before_kg(3.0f)));
  r.raised(2.5f, 3.0f);
  CHECK(near(r.full_before_kg(3.0f), 2.5f) && std::isnan(r.full_before_kg(3.2f)));
  CHECK(near(r.litter_before_kg(), 2.0f) && near(r.added_before_g(), 400));
  r.cleaned();
  CHECK(std::isnan(r.litter_before_kg()) && r.came_off(1000));
  r.refilled(500, 1.0f, 0, 5);  // a new refill forgets the raise of the last
  CHECK(std::isnan(r.full_before_kg(3.0f)));
  r.clear();
  CHECK(!r.came_off(500));
}

static void raise() {
  RaiseUndo r;
  CHECK(std::isnan(r.back_to(1000, 1.0f, 300)));
  r.raised(2.5f, 3.0f, 0);
  r.raised(3.0f, 3.4f, 5);
  CHECK(near(r.back_to(1000, 2.4f, 300), 2.5f));   // before the first raise
  CHECK(near(r.back_to(1000, 2.71f, 300), 2.8f));  // more left than that: up to the next 0.1
  CHECK(std::isnan(r.back_to(1000, 2.9f, 300)) && std::isnan(r.back_to(299, 2.4f, 300)));
  CHECK(std::isnan(r.back_to(1000, NAN, 300)));
  r.check(3.4f, false, HOUR);
  CHECK(r.on());
  r.check(3.0f, false, HOUR);  // set by hand
  CHECK(!r.on());
  r.raised(2.5f, 3.0f, 0);
  r.full_is(2.5f);
  r.check(2.5f, false, HOUR);
  CHECK(r.on());
  r.check(2.5f, true, HOUR);
  CHECK(!r.on());
  r.raised(2.5f, 3.0f, 0);
  r.check(3.0f, false, 25 * HOUR);
  CHECK(!r.on());
}

int main() {
  since();
  low_hold();
  refill();
  raise();
  printf("  %d of %d failed\n", failed, count);
  return failed != 0;
}

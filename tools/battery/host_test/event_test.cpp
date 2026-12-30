// What a wake from sleep makes of the first event: battery_power.h's part of
// battery_begin_missed_event and end_event (litterbox-battery.yaml), with the real box
// tracker of state_analyzer.h. A file of its own: test.cpp uses namespace battery,
// which has a BoxState too.
#include "idf_stub.h"
int64_t g_now_us; float g_weight_counts; int g_sck, g_bit;
float g_seq[8]; int g_seq_n, g_seq_i; bool g_dead;
int g_cause; jmp_buf g_sleep_jmp; uint64_t g_sleep_us;
int g_state; uint32_t g_cdata[4]; int g_late_n;
uint32_t g_cal = 7; uint64_t g_rtc_us, g_rtc_ticks;
#include "battery_power.h"
#include "state_analyzer.h"
#include "scale_watch.h"
#include <cassert>
#include <cmath>
#include <functional>

static BoxConfig box_config() {  // as configure_box_monitor, on the battery box
  BoxConfig c{};
  c.box_g = 1680, c.off_tol_g = 100, c.empty_tol_g = 150, c.lift_g = 1000, c.return_tol_g = 100;
  c.top_up_min_g = 300, c.scoop_min_g = 20, c.scoop_min_s = 30, c.settle_s = 30;
  c.lid_g = 491, c.dig_s = 20;
  return c;
}
/** Hundredths of a gram of noise, so that nothing is unnaturally still. */
static void feed(BoxMonitor &m, float g, int seconds) {
  for (int i = 0; i < seconds * 10; i++) m.process(g + (i % 3 - 1) * 0.5f);
}
/** The first event of a visit wake, as battery_after_boot and end_event run it. */
static BoxEvent missed_event(float tare_g, float slept_g, const std::function<void(BoxMonitor &, battery::MissedEvent &)> &what,
                             bool bump = true, int duration = 120, float left_g = 0) {
  BoxMonitor m;
  m.configure(box_config());
  battery::MissedEvent missed;
  battery::prime_box(m, tare_g, slept_g);
  missed.open(bump);
  m.begin_event(tare_g);
  what(m, missed);
  return m.finalize(missed.box_duration(duration, left_g, 100), false);
}
// weighing8: the box has been off the scale for so long that it went to sleep.
static void test_box_back_after_sleep() {
  const float FULL = 6000;
  // Washed, back empty.
  BoxEvent e = missed_event(FULL, 5, [](BoxMonitor &m, battery::MissedEvent &) { feed(m, 1690, 120); });
  assert(e.kind == BoxEventKind::DEEP_CLEAN && std::fabs(e.box_measured_g - 1690) < 2 && !e.absent);
  assert(!e.zero_valid);  // made-up readings correct no zero
  // ... and filled on the spot.
  e = missed_event(FULL, 5, [](BoxMonitor &m, battery::MissedEvent &) {
    feed(m, 1690, 20);
    for (int g = 1690; g < 5900; g += 30) m.process(g);
    feed(m, 5900, 60);
  });
  assert(e.kind == BoxEventKind::DEEP_CLEAN && std::fabs(e.litter_added_g - 4210) < 5);
  // Whatever woke it is gone and the scale still bare: 2.5 s of that is too
  // little to correct the zero by, and what it was shown first doesn't count.
  e = missed_event(FULL, 5, [](BoxMonitor &m, battery::MissedEvent &) { for (int i = 0; i < 25; i++) m.process(8); });
  assert(e.absent && !e.zero_valid);
  // Put back as it was, or scooped meanwhile.
  e = missed_event(FULL, 5, [](BoxMonitor &m, battery::MissedEvent &) { feed(m, 6010, 120); });
  assert(e.kind == BoxEventKind::LIFTED);
  e = missed_event(FULL, 5, [](BoxMonitor &m, battery::MissedEvent &) { feed(m, 5800, 120); }, true, 120, -200);
  assert(e.kind == BoxEventKind::SCOOP);
  // On the scale all along: the tare, as before. Unknown: the tare too.
  assert(battery::prime_level(6000, 5985, 1680) == 6000 && battery::prime_level(6000, 5000, 1680) == 6000);
  assert(battery::prime_level(6000, NAN, 1680) == 6000 && battery::prime_level(6000, 5, 1680) == 5);
  assert(battery::prime_level(6000, -3000, 1680) == -3000);  // the monitor itself
  assert(battery::prime_level(6000, 700, 0) == 6000 && battery::prime_level(6000, 60, 0) == 60);  // Empty Box Weight not set
  printf("box back after a long time ok\n");
}
// weighing7: what woke it is gone, and nothing has moved since.
static void test_bump() {
  auto still = [](float g, float left, bool bump, bool moved = false) {
    return missed_event(6000, 5990, [=](BoxMonitor &m, battery::MissedEvent &e) {
      e.tick(moved);
      feed(m, g, 60);
      e.tick(false);
      feed(m, g, 60);
    }, bump, 120, left).kind;
  };
  assert(still(5975, -25, true) == BoxEventKind::NONE && still(5905, -95, true) == BoxEventKind::NONE);
  // The change that woke it is still there: a scoop, or the lid.
  assert(still(5850, -150, true) == BoxEventKind::SCOOP && still(5900, -100, true) == BoxEventKind::SCOOP);
  // A smaller one that lasted (a step, or found at a check-in) is judged as before,
  assert(still(5940, -60, false) == BoxEventKind::SCOOP);
  // ... and so is one where somebody was still at work.
  assert(still(5940, -60, true, true) == BoxEventKind::SCOOP);
  // It says so once: the next event is an ordinary one.
  battery::MissedEvent e;
  e.open(true);
  assert(e.box_duration(120, -25, 100) == 0 && e.box_duration(120, -25, 100) == 120);
  e.open(true);
  assert(e.box_duration(120, NAN, 100) == 120);
  // A cat was there from the first reading of a check-in on: nothing reported it.
  using battery::Mode;
  assert(battery::event_missing(Mode::HEARTBEAT, true, true, false, 5400, 100) && battery::event_missing(Mode::VISIT, true, true, false, 5400, 100));
  assert(!battery::event_missing(Mode::HEARTBEAT, true, true, true, 5400, 100));    // it has, or had, its event
  assert(!battery::event_missing(Mode::HEARTBEAT, true, true, false, 60, 100));     // no cat
  assert(!battery::event_missing(Mode::HEARTBEAT, true, true, false, -3000, 100));  // the box taken away
  assert(!battery::event_missing(Mode::HEARTBEAT, true, false, false, 5400, 100) && !battery::event_missing(Mode::HEARTBEAT, false, true, false, NAN, 100));
  assert(!battery::event_missing(Mode::MAINTENANCE, true, true, false, 5400, 100) && !battery::event_missing(Mode::WARMUP_TRACE, true, true, false, 5400, 100));
  printf("bump ok\n");
}
// It woke with the lid off, and the box was only 9 g lighter in the end.
static void test_dig() {
  auto scooped = [](float end_g = -9, int hands_s = 60, bool lid_back = true, int dig_s = 20, bool cat = false) {
    const float LEVEL = 4597;
    BoxMonitor m;
    BoxConfig c = box_config();
    c.dig_s = dig_s;
    m.configure(c);
    battery::prime_box(m, LEVEL, LEVEL);
    m.begin_event(LEVEL);
    const float off = LEVEL - 491;
    feed(m, off, 4);
    for (int i = 0; i < hands_s * 10; i++) m.process(off + (i % 20 < 10 ? 60 : -70) * float(i % 7) / 3);
    feed(m, off + end_g, 3);
    if (lid_back) {
      for (int i = 0; i < 10; i++) m.process(LEVEL + 2500);
      feed(m, LEVEL + end_g, 8);
    }
    return m.finalize(75, cat).kind == BoxEventKind::SCOOP;
  };
  assert(scooped());
  assert(!scooped(-9, 60, true, 0));         // the mains box goes by the weight only
  assert(!scooped(-9, 10));                  // a quick look
  assert(!scooped(5));                       // looked through, nothing taken out
  assert(!scooped(-9, 60, true, 20, true));  // a cat got in
  assert(!scooped(-9, 60, false));           // not finished yet
  assert(scooped(-60, 10));                  // by the weight, as before
  assert(!scooped(-3));                      // no more than the level wanders

  // A load cell sags by a lid's weight and creeps back: nobody was there.
  const float LEVEL = 4597;
  BoxMonitor m;
  m.configure(box_config());
  battery::prime_box(m, LEVEL, LEVEL);
  auto wobble = [&](float g, int s) { for (int i = 0; i < s * 10; i++) m.process(g + (i % 20 < 10 ? 60 : -60)); };
  auto sag = [&] {
    m.begin_event(LEVEL);
    feed(m, LEVEL - 520, 4);
    wobble(LEVEL - 520, 40);
    for (int i = 0; i < 25; i++) wobble(LEVEL - 520 + i * 20, 2);
    feed(m, LEVEL - 9, 8);
    BoxEvent e = m.finalize(150, false);
    assert(e.kind == BoxEventKind::NONE && e.lid_healed);
  };
  sag();
  // Hands with the lid on are no digging, nor is what an earlier event saw.
  auto lid_off_and_on = [&](int hands_s) {
    feed(m, LEVEL - 491, 4);
    wobble(LEVEL - 491, hands_s);
    feed(m, LEVEL - 500, 3);
    for (int i = 0; i < 10; i++) m.process(LEVEL + 2500);
    feed(m, LEVEL - 9, 8);
  };
  m.begin_event(LEVEL);
  wobble(LEVEL, 40);
  feed(m, LEVEL, 4);
  lid_off_and_on(5);
  assert(m.finalize(70, false).kind == BoxEventKind::NONE);
  // The press of an earlier lid says nothing about a sag.
  m.begin_event(LEVEL);
  lid_off_and_on(30);
  assert(m.finalize(60, false).kind == BoxEventKind::SCOOP);
  sag();
  // Nor does the lid going back on end a cleaning that began before the event.
  m.begin_event(LEVEL);
  feed(m, LEVEL - 491, 5);
  assert(m.finalize(60, false).lid_off);
  m.begin_event(LEVEL - 491);
  lid_off_and_on(30);
  assert(m.finalize(60, false).kind == BoxEventKind::NONE);
  // A cat nobody recognised got in while the lid was off.
  m.begin_event(LEVEL);
  feed(m, LEVEL - 491, 4);
  wobble(LEVEL - 491, 30);
  feed(m, LEVEL - 491, 4);
  feed(m, LEVEL - 491 + 5400, 10);
  feed(m, LEVEL - 500, 4);
  for (int i = 0; i < 10; i++) m.process(LEVEL + 2500);
  feed(m, LEVEL - 9, 8);
  assert(m.finalize(90, false).kind != BoxEventKind::SCOOP);
  printf("digging ok\n");
}
// The lid was left off, and the box slept: the tracker starts over.
static void test_lid_off_asleep() {
  const float ON = 4597, OFF = ON - 491;
  auto after_sleep = [&](float lid_off_level, float g) {
    BoxMonitor m;
    m.configure(box_config());
    m.resume_lid_off(lid_off_level);
    battery::prime_box(m, OFF, OFF);
    m.begin_event(OFF);
    feed(m, OFF, 1);
    if (g > OFF + 200) for (int i = 0; i < 10; i++) m.process(ON + 2500);
    feed(m, g, 40);
    return m.finalize(60, false);
  };
  // Something moved, and the lid is still off.
  BoxEvent e = after_sleep(ON, OFF - 5);
  assert(e.lid_off && e.kind == BoxEventKind::NONE && fabsf(e.level_g - (ON - 5)) < 2);
  // It went back on: not a refill.
  e = after_sleep(ON, ON);
  assert(!e.lid_off && e.kind == BoxEventKind::NONE && fabsf(e.lid_delta_g - 491) < 5);
  // The tracker on its own takes it for one.
  assert(after_sleep(NAN, ON).kind == BoxEventKind::TOP_UP);
  // It was on all along: the box stands where it does with the lid on.
  BoxMonitor on;
  on.configure(box_config());
  on.resume_lid_off(ON);
  battery::prime_box(on, ON, ON);
  on.begin_event(ON);
  feed(on, ON, 40);
  assert(!on.finalize(40, false).lid_off);
  // A box without a lid has none to be off.
  BoxMonitor m;
  BoxConfig c = box_config();
  c.lid_g = 0;
  m.configure(c);
  m.resume_lid_off(ON);
  assert(!m.lid_off());
  printf("lid off through a sleep ok\n");
}
static void test_silence() {
  auto feed_until = [](ScaleWatch &w, uint32_t from, uint32_t to) {
    for (uint32_t t = from; t < to; t += 100) { w.check(t); w.reading(100000 + t % 700, t); }
  };
  ScaleWatch quiet;
  feed_until(quiet, 1000, 5000);
  for (uint32_t t = 5000; t < 14000; t += 100) assert(!quiet.check(t));
  assert(!quiet.check(14800) && quiet.check(15000));
  // The main loop stood still for 21 s: readings go on right after.
  ScaleWatch blocked;
  feed_until(blocked, 1000, 5000);
  assert(!blocked.check(26000));
  feed_until(blocked, 26000, 30000);
  assert(!blocked.check(30000) && !blocked.was_silent());
  // The same, but the overdue reading comes in before the look at it, as ESPHome runs them.
  for (uint32_t stall : {2100u, 3000u, 9000u, 21000u}) {
    ScaleWatch overdue;
    feed_until(overdue, 1000, 5000);
    overdue.reading(4950, 4950);
    overdue.reading(1, 4950 + stall);
    assert(!overdue.check(4950 + stall) && !overdue.check(5050 + stall));
  }
  // It stood still, and the scale is silent as well.
  ScaleWatch both;
  feed_until(both, 1000, 5000);
  for (uint32_t t = 26000; t < 35000; t += 100) assert(!both.check(t));
  assert(both.check(36000));
  assert(battery::from_before_power_cut(5000000, 12000) && !battery::from_before_power_cut(5000, 12000) && !battery::from_before_power_cut(0, 0));
  printf("silence ok\n");
}
int main() {
  const char *only = getenv("BATTERY_TEST");
  if (!only || !strcmp(only, "box_back")) test_box_back_after_sleep();
  if (!only || !strcmp(only, "bump")) test_bump();
  if (!only || !strcmp(only, "dig")) test_dig();
  if (!only || !strcmp(only, "lid")) test_lid_off_asleep();
  if (!only || !strcmp(only, "silence")) test_silence();
  printf("ALL OK\n");
}

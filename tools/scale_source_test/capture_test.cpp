// components/scale_source/capture_math.h: a few seconds of raw counts into a mean and a spread.
#undef NDEBUG
#include <cassert>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include "components/scale_source/capture_math.h"
using namespace esphome::scale_source;

/** `per_s` readings a second of `level` +- 1 in turn, from `from`, for `n` readings or until it is done. */
static Capture feed(CaptureMath &m, uint32_t from, int per_s, float level, uint32_t *done_after) {
  Capture c{};
  for (uint32_t t = 0, i = 0; t <= 10000; t++) {
    if (t == i * 1000 / per_s) m.add(level + (i++ % 2 ? -1.0f : 1.0f), from + t);
    if (m.poll(from + t, &c)) {
      if (done_after) *done_after = t;
      return c;
    }
  }
  assert(false);
  return c;
}

static void mean_and_spread() {
  CaptureMath m;
  Capture c{};
  assert(!m.running() && !m.poll(0, &c));
  m.add(1.0f, 0);  // nothing asked for
  m.start(100, 5000);
  assert(m.running());
  uint32_t after = 0;
  c = feed(m, 100, 10, 8000000.0f, &after);
  assert(c.ok && c.id == 1 && c.n == 50 && after == 5000);
  assert(fabsf(c.mean[0] - 8000000.0f) <= 0.5f && fabsf(c.sd[0] - 1.01f) <= 0.02f);
  assert(!m.running() && !m.poll(99999, &c));  // told once
  m.start(20000, 5000);
  c = feed(m, 20000, 80, -8000000.0f, &after);
  assert(c.ok && c.id == 2 && c.n == 400 && after == 5000);
  assert(fabsf(c.mean[0] + 8000000.0f) <= 0.5f && fabsf(c.sd[0] - 1.0f) <= 0.02f);
}

/** Readings every 100 ms from `from` + `first` to `from` + `last`. */
static void steady(CaptureMath &m, uint32_t from, uint32_t first, uint32_t last) {
  Capture c{};
  for (uint32_t t = first; t <= last; t += 100) {
    m.add(5.0f, from + t);
    assert(!m.poll(from + t, &c));
  }
}

static void failures() {
  Capture c{};
  CaptureMath m;
  m.start(0, 5000);  // 1000 ms without one is still fine
  steady(m, 0, 1000, 1000);
  steady(m, 0, 2000, 2000);
  assert(!m.poll(3000, &c));
  assert(m.poll(3001, &c) && !c.ok && c.id == 1 && std::isnan(c.mean[0]) && std::isnan(c.sd[0]) && !m.running());
  // A late reading does not make up for the gap.
  m.start(0, 5000);
  steady(m, 0, 0, 1000);
  m.add(5.0f, 2001);
  assert(m.poll(2001, &c) && !c.ok);
  // None at all, from the start on.
  m.start(0, 5000);
  assert(!m.poll(1000, &c) && m.poll(1001, &c) && !c.ok && c.n == 0);
  // Silent at the end of the window.
  m.start(0, 5000);
  steady(m, 0, 0, 3900);
  assert(m.poll(5000, &c) && !c.ok);
  // The poll is late, the readings were not.
  m.start(0, 5000);
  steady(m, 0, 0, 4900);
  assert(m.poll(9000, &c) && c.ok && c.n == 50);
  // One reading says nothing about steadiness.
  m.start(0, 500);
  m.add(5.0f, 0);
  assert(m.poll(500, &c) && !c.ok);
  // The ends of the chip's range.
  for (float end : {8388607.0f, -8388608.0f}) {
    m.start(0, 5000);
    steady(m, 0, 0, 500);
    m.add(end, 600);
    assert(m.poll(600, &c) && !c.ok);
  }
  m.start(0, 500);
  m.add(8388606.0f, 0), m.add(-8388607.0f, 100);
  assert(m.poll(500, &c) && c.ok);
}

static void wrap_and_again() {
  CaptureMath m;
  const uint32_t before_wrap = 0xFFFFFFFFu - 2000;
  m.start(before_wrap, 5000);
  uint32_t after = 0;
  Capture c = feed(m, before_wrap, 10, 1000.0f, &after);
  assert(c.ok && c.n == 50 && after == 5000);
  // Asked again halfway: the first is forgotten.
  m.start(0, 5000);
  steady(m, 0, 0, 2000);
  m.start(2050, 5000);
  c = feed(m, 2050, 10, 3000.0f, &after);
  assert(c.ok && c.id == 3 && c.n == 50 && after == 5000 && fabsf(c.mean[0] - 3000.0f) <= 0.5f);
}

int main() {
  mean_and_spread(), failures(), wrap_and_again();
  puts("ALL OK");
}

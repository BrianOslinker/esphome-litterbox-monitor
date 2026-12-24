#pragma once
// The pretend world: a virtual clock, a scripted HX711 and the reset reason.
//
// Scenario file (SIM_SCENARIO), one step per line:
//   <seconds> <grams> [noise_g]   absolute weight, bare board = 0
//   <seconds> silent              the HX711 gives nothing
//   <seconds> stuck               the HX711 repeats one value exactly
//   press <button name>
// At the end the process stops as SIM_END says: power (nothing flushed) or
// restart (clean shutdown). SIM_RESET is the reset reason: power or software.
#include <sys/select.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

// Sleeping moves the clock instead of waiting. Defined here, these win over
// libc's for everything linked into the program.
static uint64_t sim_ns = 5000000000ULL;
extern "C" int nanosleep(const struct timespec *t, struct timespec *) {
  sim_ns += t->tv_sec * 1000000000ULL + t->tv_nsec;
  return 0;
}
extern "C" int clock_gettime(clockid_t, struct timespec *t) {
  sim_ns += 200;
  t->tv_sec = sim_ns / 1000000000ULL;
  t->tv_nsec = sim_ns % 1000000000ULL;
  return 0;
}

// The main loop waits here between passes; nothing ever arrives.
int select(int, fd_set *r, fd_set *, fd_set *, struct timeval *t) {
  if (r) FD_ZERO(r);
  sim_ns += t ? t->tv_sec * 1000000000ULL + t->tv_usec * 1000ULL : 1000000ULL;
  return 0;
}

enum { ESP_RST_POWERON, ESP_RST_SW, ESP_RST_PANIC, ESP_RST_INT_WDT, ESP_RST_TASK_WDT, ESP_RST_WDT };
inline int esp_reset_reason() {
  const char *r = getenv("SIM_RESET");
  return r && !strcmp(r, "software") ? ESP_RST_SW : ESP_RST_POWERON;
}

static const float SIM_COUNTS_PER_KG = 20000.0f;

struct SimStep { double from, to; enum { LEVEL, SILENT, STUCK } kind; float g, noise; };
struct SimPress { double at; std::string name; bool done; };
struct Sim {
  std::vector<SimStep> steps;
  std::vector<SimPress> presses;
  double end = 0;
  uint64_t t0 = sim_ns;
  std::mt19937 rng{1};
  float last = 0;
  Sim() {
    std::ifstream f(getenv("SIM_SCENARIO"));
    std::string line;
    while (std::getline(f, line)) {
      std::istringstream s(line);
      std::string a, b;
      if (!(s >> a) || a[0] == '#') continue;
      if (a == "press") { std::getline(s >> std::ws, b); presses.push_back({end, b, false}); continue; }
      double d = atof(a.c_str());
      s >> b;
      float noise = 0.5f;
      SimStep st{end, end + d, SimStep::LEVEL, 0, 0};
      if (b == "silent") st.kind = SimStep::SILENT;
      else if (b == "stuck") st.kind = SimStep::STUCK;
      else { s >> noise; st.g = atof(b.c_str()); st.noise = s.fail() ? 0.5f : noise; }
      steps.push_back(st);
      end += d;
    }
  }
  double t() const { return (sim_ns - t0) / 1e9; }
  /** One HX711 poll. */
  bool read(float *counts) {
    double now = t();
    for (auto &s : steps) {
      if (now >= s.to) continue;
      if (s.kind == SimStep::SILENT) return false;
      if (s.kind == SimStep::LEVEL) last = roundf((s.g + std::normal_distribution<float>(0, s.noise)(rng)) / 1000.0f * SIM_COUNTS_PER_KG);
      *counts = last;
      return true;
    }
    finish();
    return false;
  }
  void finish() {
    fflush(stdout);
    const char *e = getenv("SIM_END");
    if (e && !strcmp(e, "restart")) raise(SIGTERM);
    else _exit(0);
  }
};
inline Sim &sim() { static Sim s; return s; }
inline float sim_env(const char *k, float d) { const char *v = getenv(k); return v ? atof(v) : d; }

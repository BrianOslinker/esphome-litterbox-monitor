// The end of a recording: what the scale and firmware were (visit_blob.h).
#include <string>

#include "visit_blob.h"

static int failed = 0;
#define CHECK(x) \
  if (!(x)) printf("FAIL %d: %s\n", __LINE__, #x), failed++

static std::string trailer(const BlobCalibration &cal) {
  static WeightBuffer buf;
  static VisitRecorder rec;
  BoxEvent box{};
  BlobConfig cfg{};
  cfg.calibration = cal;
  BlobEnd e{};
  e.box = &box;
  e.project = "p";
  e.version = "v";
  e.build = "0123abcd";
  std::string out;
  CHECK(rec.write_trailer(buf, e, cfg, [&out](const char *d, size_t n) { out.append(d, n); return true; }) == out.size());
  return out;
}

static bool ends(const std::string &s, const std::string &tail) {
  return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

int main() {
  const std::string fw = ",\"fw\":{\"project\":\"p\",\"version\":\"v\",\"build\":\"0123abcd\"}}";
  const float trims[4] = {1.0f, -0.5f, 1.25f, 0.75f};
  CHECK(ends(trailer({-52830.0f, 100942.0f, 1790000000, 3.5f, trims, 4}),
             ",\"calibration\":{\"coefficient\":-52830,\"tare\":100942,\"at\":1790000000,\"zero_drift\":3.5,"
             "\"trims\":[1,-0.5,1.25,0.75]}" + fw));
  CHECK(ends(trailer({1.0f, 0.0f, 0, NAN, nullptr, 0}),
             ",\"calibration\":{\"coefficient\":1,\"tare\":0,\"at\":null,\"zero_drift\":null}" + fw));
  puts(failed ? "FAILED" : "ALL OK");
  return failed != 0;
}

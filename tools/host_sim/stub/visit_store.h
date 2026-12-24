#pragma once
// Stand-in for the flash journal: prints each finished record's trailer.
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
class VisitStore {
 public:
  using FrameSource = std::function<const uint8_t *(uint32_t, uint32_t *)>;
  void kick() {}
  bool open(FrameSource) { if (open_) return false; open_ = true; body_.clear(); return true; }
  void step(uint32_t) {}
  bool drain(uint32_t) { return open_; }
  bool append(const char *d, size_t n) { if (open_) body_.append(d, n); return open_; }
  bool close(const uint8_t *) { if (!open_) return false; open_ = false; printf("REC %s\n", body_.c_str()); return true; }
  void discard() { open_ = false; }
  // The ring stays large enough here (see sim build flags): nothing is read back.
  const int16_t *samples_on_flash() const { return nullptr; }
  int samples_written() const { return 0; }
 private:
  bool open_ = false;
  std::string body_;
};
inline VisitStore &get_visit_store() { static VisitStore s; return s; }

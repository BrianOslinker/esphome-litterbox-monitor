#pragma once
// Flash as it behaves: a write only clears bits, an erase sets a sector to ones,
// and the power can go after any byte written (`left`).
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>
using esp_err_t = int;
enum { ESP_OK = 0, ESP_FAIL = -1 };
enum { ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, ESP_PARTITION_MMAP_DATA };
using esp_partition_mmap_handle_t = int;
struct esp_partition_t { uint32_t size; };
struct PowerCut {};
struct FakeFlash {
  esp_partition_t part;
  std::vector<uint8_t> bytes;
  explicit FakeFlash(uint32_t sectors = 80) : part{sectors * 4096}, bytes(sectors * 4096, 0xFF) {}
  long left = -1;  // bytes until the power goes; -1 never
  long good = -1;  // bytes until a write fails with the power still on; -1 never
  long written = 0;
};
inline FakeFlash &flash() { static FakeFlash f; return f; }
inline const esp_partition_t *esp_partition_find_first(int, int, const char *) { return &flash().part; }
inline esp_err_t esp_partition_mmap(const esp_partition_t *, size_t, size_t, int, const void **out,
                                    esp_partition_mmap_handle_t *) {
  *out = flash().bytes.data();
  return ESP_OK;
}
inline esp_err_t esp_partition_write(const esp_partition_t *, size_t off, const void *src, size_t n) {
  FakeFlash &f = flash();
  for (size_t i = 0; i < n; i++) {
    if (f.left == 0) throw PowerCut{};
    if (f.left > 0) f.left--;
    if (f.good == 0) return ESP_FAIL;
    if (f.good > 0) f.good--;
    f.bytes.at(off + i) &= static_cast<const uint8_t *>(src)[i];
    f.written++;
  }
  return ESP_OK;
}
inline esp_err_t esp_partition_erase_range(const esp_partition_t *, size_t off, size_t n) {
  memset(&flash().bytes.at(off), 0xFF, n);
  return ESP_OK;
}

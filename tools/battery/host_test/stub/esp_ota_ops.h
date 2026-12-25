#include "idf_stub.h"
struct esp_partition_t { uint32_t size; };
inline const esp_partition_t *esp_ota_get_running_partition() {
  static const esp_partition_t p = {2031616};
  return &p;
}

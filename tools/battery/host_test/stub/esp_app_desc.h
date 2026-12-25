#include "idf_stub.h"
struct esp_app_desc_t { char project_name[32]; uint8_t app_elf_sha256[32]; };
inline const esp_app_desc_t *esp_app_get_description() {
  static const esp_app_desc_t d = {"litterbox-2", {0x7b, 0xe2, 0x03, 0x12, 0xff}};
  return &d;
}

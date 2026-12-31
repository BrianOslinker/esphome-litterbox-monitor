#pragma once
#include <cstdio>
#include <esp_app_desc.h>

namespace esphome::litterbox {

/** Which firmware this is exactly: the first 8 hex characters of its ELF's SHA-256. */
inline const char *running_build() {
  static char build[9];
  const uint8_t *sha = esp_app_get_description()->app_elf_sha256;
  snprintf(build, sizeof(build), "%02x%02x%02x%02x", sha[0], sha[1], sha[2], sha[3]);
  return build;
}

}  // namespace esphome::litterbox

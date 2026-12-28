#pragma once
// Which firmware this is, for the check-in. Needs the chip: tools/host_sim has its own.
#include <esp_app_desc.h>
#include <esp_ota_ops.h>

#include "box_messages.h"

namespace box {

/** This build's id: the first 8 hex characters of its ELF's SHA-256. */
inline const char *running_build() {
  static char fw[9];
  const uint8_t *h = esp_app_get_description()->app_elf_sha256;
  snprintf(fw, sizeof(fw), "%02x%02x%02x%02x", h[0], h[1], h[2], h[3]);
  return fw;
}

inline void build_info(CheckIn &c) {
  c.fw = running_build();
  c.project = esp_app_get_description()->project_name;
  c.chip = CONFIG_IDF_FIRMWARE_CHIP_ID;
  c.slot = esp_ota_get_running_partition()->size;
}

}  // namespace box

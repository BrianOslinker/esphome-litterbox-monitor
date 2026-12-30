#pragma once
#include "box_messages.h"
namespace box {
inline const char *running_build() { return "00000000"; }
inline void build_info(CheckIn &c) { c.fw = running_build(), c.project = "sim", c.chip = 0, c.slot = 0; }
}  // namespace box

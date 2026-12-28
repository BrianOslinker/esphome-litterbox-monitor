#pragma once
#include "box_messages.h"
namespace box {
inline void build_info(CheckIn &c) { c.fw = "00000000", c.project = "sim", c.chip = 0, c.slot = 0; }
}  // namespace box

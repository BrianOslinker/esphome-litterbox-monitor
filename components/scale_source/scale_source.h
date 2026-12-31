#pragma once
// What the setup page needs of a scale, one cell or four. All in raw counts. Main loop only.

#include <cstdint>

#include "capture_math.h"

namespace esphome::scale_source {

class ScaleSource {
 public:
  virtual uint8_t cells() const = 0;
  virtual void start_capture(uint32_t ms) = 0;
  /** The last finished one; false if there is none. */
  virtual bool capture(Capture *out) const = 0;
  /** A capture is under way. */
  virtual bool measuring() const = 0;
  /** Counts now; NAN if silent for over 1 s. */
  virtual float live() const = 0;
  /** A bit per silent cell. */
  virtual uint8_t missing_mask() const = 0;
};

}  // namespace esphome::scale_source

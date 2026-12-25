#pragma once
// Battery box: fetches a firmware file from the app into the other app slot, a little
// at a time from the main loop, so that the scale keeps being read meanwhile.
//
// Built from the same parts as ESPHome's own `ota: platform: http_request`: its
// HTTP client and its flash writer. That platform's flash() has no overall time
// limit, holds the main loop until it is done, logs the address and doesn't say
// what went wrong, so it isn't used itself.

#include <cstdint>
#include <memory>
#include <string>

#include "esphome/components/http_request/http_request.h"
#include "esphome/components/ota/ota_backend_factory.h"
#include "esphome/core/helpers.h"

#include "battery_ota_logic.h"

namespace esphome::battery_ota {

class Download {
 public:
  bool active() const { return this->stage_ != Stage::OFF; }
  /** All bytes are written; finish() is next. */
  bool complete() const { return this->stage_ == Stage::COMPLETE; }

  void start(http_request::HttpRequestComponent *http, std::string &&url, uint32_t size);
  /**
   * The next piece, from the main loop. Returns why it failed (and has stopped
   * then), or NONE. Blocks for some 50 ms, up to a few 100 ms when a flash block
   * is erased; the first call for up to a few seconds, as the name lookup and the
   * connection can't be split up.
   */
  battery::Reason step();
  /**
   * Checks the whole file and switches the boot slot to it: the next restart
   * starts it. Blocks for a second or two. NONE = done, now restart; otherwise
   * nothing has been switched.
   */
  battery::Reason finish(const battery::Notice &notice);
  void stop();

 protected:
  enum class Stage : uint8_t { OFF, CONNECT, READ, COMPLETE };

  battery::Reason connect_();
  battery::Reason read_();

  http_request::HttpRequestComponent *http_{nullptr};
  std::shared_ptr<http_request::HttpContainer> response_;
  ota::OTABackendPtr flash_;
  std::unique_ptr<uint8_t[]> buf_;
  std::string url_;  // holds the secret code: never log it
  uint32_t size_{0};
  uint32_t start_ms_{0};
  uint32_t last_data_ms_{0};
  Stage stage_{Stage::OFF};
  HighFrequencyLoopRequester fast_;
};

}  // namespace esphome::battery_ota

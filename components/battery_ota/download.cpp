#include "download.h"

#include <cinttypes>
#include <cstdio>
#include <cstring>

#include <esp_app_desc.h>
#include <esp_ota_ops.h>

#include "esphome/components/watchdog/watchdog.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace esphome::battery_ota {

static const char *const TAG = "battery_ota";

// The whole download, however it trickles in: the radio is on all the while.
static const uint32_t TOTAL_LIMIT_MS = 120000;
static const uint32_t NO_DATA_LIMIT_MS = 10000;
// One step() reads for this long at most, so that the scale's 100 ms are kept.
static const uint32_t STEP_MS = 40;
static const size_t BUF_SIZE = 2048;
// Checking 1.1 MB twice takes a second or two; the main loop's watchdog is 5 s.
static const uint32_t FINISH_WATCHDOG_MS = 20000;

void Download::start(http_request::HttpRequestComponent *http, std::string &&url, uint32_t size) {
  this->stop();
  this->http_ = http;
  this->url_ = std::move(url);
  this->size_ = size;
  this->start_ms_ = millis();
  this->stage_ = Stage::CONNECT;
  this->fast_.start();
}

void Download::stop() {
  if (this->response_ != nullptr) this->response_->end();
  this->response_.reset();
  if (this->flash_ != nullptr) this->flash_->abort();
  this->flash_.reset();  // lets go of ESPHome's update lock
  this->buf_.reset();
  this->url_.clear();
  this->stage_ = Stage::OFF;
  this->fast_.stop();
}

battery::Reason Download::step() {
  battery::Reason failed = battery::Reason::NONE;
  if (this->stage_ == Stage::CONNECT) {
    failed = this->connect_();
  } else if (this->stage_ == Stage::READ) {
    failed = this->read_();
  }
  if (failed == battery::Reason::NONE && this->active() && !this->complete() &&
      millis() - this->start_ms_ >= TOTAL_LIMIT_MS) {
    ESP_LOGW(TAG, "Download not finished after %" PRIu32 " s", TOTAL_LIMIT_MS / 1000);
    failed = battery::Reason::DOWNLOAD;
  }
  if (failed != battery::Reason::NONE) this->stop();
  return failed;
}

battery::Reason Download::connect_() {
  if (this->response_ == nullptr) {
    this->response_ = this->http_->begin(this->url_.c_str(), "GET", {}, {}, {}, this->http_->get_timeout());
    if (this->response_ == nullptr) {
      ESP_LOGW(TAG, "The download could not be started");
      return battery::Reason::DOWNLOAD;
    }
  }
  switch (this->response_->poll()) {
    case http_request::HttpRequestProgress::HTTP_REQUEST_PROGRESS_PENDING:
      return battery::Reason::NONE;
    case http_request::HttpRequestProgress::HTTP_REQUEST_PROGRESS_FAILED:
      ESP_LOGW(TAG, "No connection to Pet Assistant");
      return battery::Reason::DOWNLOAD;
    case http_request::HttpRequestProgress::HTTP_REQUEST_PROGRESS_DONE:
      break;
  }
  // Redirects are turned off (litterbox-battery.yaml), so they end here too.
  if (this->response_->status_code != http_request::HTTP_STATUS_OK) {
    ESP_LOGW(TAG, "Pet Assistant answered with status %d", this->response_->status_code);
    return battery::Reason::DOWNLOAD;
  }
  if (this->response_->content_length != this->size_) {
    ESP_LOGW(TAG, "The file has %zu bytes, the notice says %" PRIu32, this->response_->content_length, this->size_);
    return battery::Reason::CHECKSUM;
  }
  this->flash_ = ota::make_ota_backend();
  const ota::OTAResponseTypes err = this->flash_->begin(this->size_);
  if (err != ota::OTA_RESPONSE_OK) {
    ESP_LOGE(TAG, "The app slot can't be written: error 0x%02X", err);
    return battery::Reason::DOWNLOAD;
  }
  this->buf_ = std::make_unique<uint8_t[]>(BUF_SIZE);
  this->last_data_ms_ = millis();
  this->stage_ = Stage::READ;
  return battery::Reason::NONE;
}

battery::Reason Download::read_() {
  const uint32_t begin = millis();
  while (millis() - begin < STEP_MS) {
    const int n = this->response_->read_available(this->buf_.get(), BUF_SIZE);
    if (n < 0) {
      ESP_LOGW(TAG, "The connection broke after %zu bytes", this->response_->get_bytes_read());
      return battery::Reason::DOWNLOAD;
    }
    if (n == 0) {
      if (millis() - this->last_data_ms_ < NO_DATA_LIMIT_MS) break;
      ESP_LOGW(TAG, "Nothing more came after %zu bytes", this->response_->get_bytes_read());
      return battery::Reason::DOWNLOAD;
    }
    this->last_data_ms_ = millis();
    const ota::OTAResponseTypes err = this->flash_->write(this->buf_.get(), n);
    if (err != ota::OTA_RESPONSE_OK) {
      ESP_LOGE(TAG, "Writing the firmware failed: error 0x%02X", err);
      // MAGIC: it isn't a firmware at all.
      return err == ota::OTA_RESPONSE_ERROR_MAGIC ? battery::Reason::CHECKSUM : battery::Reason::DOWNLOAD;
    }
    if (this->response_->get_bytes_read() >= this->size_) {
      ESP_LOGI(TAG, "Downloaded %" PRIu32 " bytes in %.1f s", this->size_, (millis() - this->start_ms_) / 1000.0f);
      this->response_->end();
      this->stage_ = Stage::COMPLETE;
      break;
    }
  }
  return battery::Reason::NONE;
}

battery::Reason Download::finish(const battery::Notice &notice) {
  // The build has to be the one the notice names: that is how the image that
  // runs next, and the record, recognise it.
  esp_app_desc_t app;
  char build[9] = {};
  if (esp_ota_get_partition_description(esp_ota_get_next_update_partition(nullptr), &app) == ESP_OK)
    snprintf(build, sizeof(build), "%02x%02x%02x%02x", app.app_elf_sha256[0], app.app_elf_sha256[1],
             app.app_elf_sha256[2], app.app_elf_sha256[3]);
  if (strcmp(build, notice.fw) != 0) {
    ESP_LOGE(TAG, "The file holds build %s, not %s", build[0] ? build : "unknown", notice.fw);
    this->stop();
    return battery::Reason::CHECKSUM;
  }
  watchdog::WatchdogManager wdm(FINISH_WATCHDOG_MS);
  this->flash_->set_update_md5(notice.md5);
  const ota::OTAResponseTypes err = this->flash_->end();
  // On success the update lock stays taken until the restart.
  this->stop();
  switch (err) {
    case ota::OTA_RESPONSE_OK:
      return battery::Reason::NONE;
    case ota::OTA_RESPONSE_ERROR_MD5_MISMATCH:
    case ota::OTA_RESPONSE_ERROR_UPDATE_END:  // the image's own check
      ESP_LOGE(TAG, "The file is damaged: error 0x%02X", err);
      return battery::Reason::CHECKSUM;
    default:
      ESP_LOGE(TAG, "The new firmware could not be made the next to start: error 0x%02X", err);
      return battery::Reason::DOWNLOAD;
  }
}

}  // namespace esphome::battery_ota

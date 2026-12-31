#pragma once
#include <cstdio>
#include <string>
/** Every warning so far, a line each. */
inline std::string &warnings() { static std::string w; return w; }
#define ESP_LOGE(tag, ...) do { (void) (tag); } while (0)
#define ESP_LOGW(tag, ...) \
  do { char line_[200]; (void) (tag); snprintf(line_, sizeof(line_), __VA_ARGS__); warnings() += std::string(line_) + "\n"; } while (0)
#define ESP_LOGI(tag, ...) do { (void) (tag); } while (0)
#define ESP_LOGD(tag, ...) do { (void) (tag); } while (0)

#pragma once
// What the pages need on top of tools/totals_test's stub.
#define Component StubComponent
#define Application StubApplication
#define App StubApp
#include "esphome_stub.h"
#undef Component
#undef Application
#undef App

#include <deque>

enum { HTTP_GET, HTTP_POST };

struct AsyncWebServerResponse {
  std::map<std::string, std::string> headers;
  void addHeader(const char *name, const char *value) { headers[name] = value; }
};

namespace esphome {

namespace setup_priority {
inline constexpr float WIFI = 250;
}

/** defer(): the next pass of the main loop. */
inline std::deque<std::function<void()>> deferred;
class Component : public StubComponent {
 protected:
  void defer(std::function<void()> f) { deferred.push_back(std::move(f)); }
};

struct Application : StubApplication {
  int reboots = 0;
  void safe_reboot() { reboots++; }
};
inline Application App;

inline bool operator==(const StringRef &a, const char *b) { return a.s == b; }

template<typename... T> struct Trigger {
  int fired = 0;
  void trigger(T...) { fired++; }
};
struct Mutex {};
struct LockGuard {
  explicit LockGuard(Mutex &) {}
};
inline uint32_t random_uint32() { return 4242; }

}  // namespace esphome

class AsyncWebServerRequest {
 public:
  static constexpr size_t URL_BUF_SIZE = 64;
  int method_ = HTTP_GET;
  std::string url;
  std::map<std::string, std::string> args;
  int code = 0;
  std::string body, location;
  AsyncWebServerResponse response;

  esphome::StringRef url_to(char (&)[URL_BUF_SIZE]) const { return esphome::StringRef(url); }
  int method() const { return method_; }
  std::string arg(const char *name) const { return args.count(name) ? args.at(name) : ""; }
  bool hasArg(const char *name) const { return args.count(name) != 0; }
  void send(int c, const char * = "", const char *b = "") { code = c, body = b; }
  void send(AsyncWebServerResponse *) { code = 200; }
  void redirect(const char *to) { code = 302, location = to; }
  AsyncWebServerResponse *beginResponse(int, const char *, const uint8_t *, size_t) { return &response; }
};

struct AsyncWebHandler {
  virtual ~AsyncWebHandler() = default;
  virtual bool canHandle(AsyncWebServerRequest *) const = 0;
  virtual void handleRequest(AsyncWebServerRequest *) = 0;
};

namespace esphome::web_server_base {
struct WebServerBase {
  void init() {}
  void add_handler(AsyncWebHandler *) {}
};
}  // namespace esphome::web_server_base

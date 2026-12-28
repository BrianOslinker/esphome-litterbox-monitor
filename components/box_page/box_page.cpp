#include "box_page.h"

#include "esphome/core/log.h"

namespace esphome::box_page {

static const char *const TAG = "box_page";

void BoxPage::setup() {
  this->base_->init();
  this->base_->add_handler(this);
}

void BoxPage::dump_config() { ESP_LOGCONFIG(TAG, "Page: /status (%u bytes)", static_cast<unsigned>(this->page_len_)); }

void BoxPage::set_status(const char *json) {
  LockGuard guard(this->lock_);
  this->json_ = json;
}

bool BoxPage::canHandle(AsyncWebServerRequest *request) const {
  char buf[AsyncWebServerRequest::URL_BUF_SIZE];
  StringRef url = request->url_to(buf);
  if (request->method() == HTTP_GET) {
    // Needs a value (/?all=1): hasArg() doesn't see a bare name.
    if (url == "/") return !request->hasArg("all");
    return url == "/status" || url == "/status/" || url == "/status/state";
  }
  if (request->method() == HTTP_POST) return url == "/status/restart" || (this->sleeps_ && url == "/status/awake");
  return false;
}

void BoxPage::handleRequest(AsyncWebServerRequest *request) {
  char buf[AsyncWebServerRequest::URL_BUF_SIZE];
  StringRef url = request->url_to(buf);
  if (url == "/") {
    request->redirect("/status");
    return;
  }
  if (url == "/status/state") {
    std::string json;
    {
      LockGuard guard(this->lock_);
      json = this->json_;
    }
    if (json.empty())
      request->send(503);
    else
      request->send(200, "application/json", json.c_str());
    return;
  }
  if (url == "/status/restart") {
    ESP_LOGI(TAG, "Restart asked for on the page");
    this->defer([this]() { this->restart_trigger_.trigger(); });
    request->send(200);
    return;
  }
  if (url == "/status/awake") {
    this->defer([this]() { this->awake_trigger_.trigger(); });
    request->send(200);
    return;
  }
  auto *response = request->beginResponse(200, "text/html", this->page_, this->page_len_);
  response->addHeader("Content-Encoding", "gzip");
  response->addHeader("Cache-Control", "no-cache");
  request->send(response);
}

}  // namespace esphome::box_page

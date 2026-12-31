#pragma once
// A broker, and ESPHome's client for it. The broker keeps retained messages and
// sends a client its own messages back, as Mosquitto does.
#include <atomic>
#include <deque>
#include <functional>
#include <memory>

#include "esphome_stub.h"

struct Sent {
  std::string topic, payload;
  int qos;
  bool retain;
  uint32_t ms;
};
struct FakeBroker {
  std::map<std::string, std::string> kept;
  std::vector<Sent> sent;  // by the box
};
inline FakeBroker fake_broker;

inline bool topic_matches(const std::string &topic, const std::string &filter) {
  size_t t = 0, f = 0;
  while (f < filter.size()) {
    if (filter[f] == '+') {
      while (t < topic.size() && topic[t] != '/') t++;
      f++;
    } else if (t < topic.size() && topic[t] == filter[f]) {
      t++, f++;
    } else {
      return false;
    }
  }
  return t == topic.size();
}

struct esp_mqtt_client {
  std::function<int(const char *topic, const char *data, int len, int qos, int retain)> publish;
};
using esp_mqtt_client_handle_t = esp_mqtt_client *;
inline int esp_mqtt_client_publish(esp_mqtt_client_handle_t client, const char *topic, const char *data, int len,
                                   int qos, int retain) {
  return client->publish(topic, data, len, qos, retain);
}

namespace esphome::mqtt {
class MQTTBackendESP32 {
 protected:
  friend class MQTTClientComponent;
  std::unique_ptr<esp_mqtt_client> handler_{new esp_mqtt_client};
  std::atomic<uint16_t> acked_msg_id_{0};
};
class MQTTClientComponent {
 public:
  MQTTClientComponent() {
    this->mqtt_backend_.handler_->publish = [this](const char *topic, const char *data, int len, int qos, int retain) {
      if (!this->publish(topic, data, len, qos, retain)) return -1;
      if (this->during_publish) this->during_publish();
      if (this->confirms) this->mqtt_backend_.acked_msg_id_ = this->next_id_;
      return int(this->next_id_++);
    };
  }
  /** False: takes messages and never answers for them, as when the connection is dying. */
  bool confirms = true;
  /** Runs inside a confirmed publish, while it is still under way. */
  std::function<void()> during_publish;
  template<typename F> void subscribe(const std::string &topic, F callback, uint8_t = 0) {
    this->subscriptions_.push_back({topic, callback});
  }
  template<typename F> void set_on_connect(F f) { this->on_connect_ = f; }
  template<typename F> void set_on_disconnect(F f) { this->on_disconnect_ = f; }
  bool is_connected() const { return this->connected_; }
  bool publish(const char *topic, const char *payload, size_t len, uint8_t qos = 0, bool retain = false) {
    if (!this->connected_ || this->full) return false;
    if (this->lose_empty && len == 0) return true;  // the connection goes before it is out
    fake_broker.sent.push_back({topic, {payload, len}, qos, retain, fake_ms});
    this->arrives(topic, {payload, len}, retain);
    return true;
  }
  bool publish(const std::string &topic, const std::string &payload, uint8_t qos = 0, bool retain = false) {
    return this->publish(topic.c_str(), payload.data(), payload.size(), qos, retain);
  }

  /** A message at the broker, from anyone. */
  void arrives(const std::string &topic, const std::string &payload, bool retain) {
    if (retain && payload.empty())
      fake_broker.kept.erase(topic);
    else if (retain)
      fake_broker.kept[topic] = payload;
    if (this->connected_ && !this->deaf) this->deliver_(topic, payload);
  }
  void connect() {
    this->connected_ = true;
    this->on_connect_(false);
    this->late_ = 3;
    for (const auto &[topic, payload] : fake_broker.kept) this->deliver_(topic, payload);
  }
  void disconnect() {
    this->connected_ = false;
    this->waiting_.clear();
    if (this->on_disconnect_) this->on_disconnect_(0);
  }
  /** Hands over what came in, as ESPHome's loop does. */
  void loop() {
    if (this->late_ > 0) {  // what was kept takes a while to come
      this->late_--;
      return;
    }
    for (; !this->waiting_.empty(); this->waiting_.pop_front()) this->waiting_.front()();
  }

  void loop_one() {
    this->waiting_.front()();
    this->waiting_.pop_front();
  }

  bool full{false};        // takes no more to send
  bool lose_empty{false};  // empty messages don't get out
  bool deaf{false};        // nothing gets in

 protected:
  struct Subscription {
    std::string topic;
    std::function<void(StringRef, StringRef)> callback;
  };
  void deliver_(const std::string &topic, const std::string &payload) {
    for (const auto &s : this->subscriptions_)
      if (topic_matches(topic, s.topic))
        this->waiting_.push_back([=] { s.callback(StringRef(topic), StringRef(payload)); });
  }
  MQTTBackendESP32 mqtt_backend_;
  uint16_t next_id_{1};
  bool connected_{false};
  int late_{0};
  std::function<void(bool)> on_connect_;
  std::function<void(int)> on_disconnect_;
  std::vector<Subscription> subscriptions_;
  std::deque<std::function<void()>> waiting_;
};
}  // namespace esphome::mqtt

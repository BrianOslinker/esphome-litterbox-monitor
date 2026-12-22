#pragma once
// Publishing with the broker's word for it. MQTTClientComponent::publish() is
// true once the client has taken the bytes. It keeps them in RAM, and drops
// them after 30 s without a connection: too early to call a visit delivered.
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "esphome/components/mqtt/mqtt_client.h"

// ESPHome records the id of the last message the broker confirmed, but keeps it
// protected, in classes that can't be derived from. An explicit instantiation
// may name protected members. A rename there fails the compile, not the box.
namespace mqtt_peek {
using Client = esphome::mqtt::MQTTClientComponent;
using Backend = esphome::mqtt::MQTTBackendESP32;
Backend &backend(Client &c);
esp_mqtt_client_handle_t handle(Backend &b);
uint16_t confirmed(Backend &b);
template<auto M> struct InClient {
  friend Backend &backend(Client &c) { return c.*M; }
};
template<auto Handler, auto Acked> struct InBackend {
  friend esp_mqtt_client_handle_t handle(Backend &b) { return (b.*Handler).get(); }
  friend uint16_t confirmed(Backend &b) { return (b.*Acked).load(); }
};
template struct InClient<&Client::mqtt_backend_>;
template struct InBackend<&Backend::handler_, &Backend::acked_msg_id_>;
}  // namespace mqtt_peek

/**
 * Publishes at QoS 1 and waits for the broker to confirm it. False if it didn't
 * in time, or the connection went: send it again later, so a copy may arrive.
 * Blocks, so not for the main loop. It must be the only QoS 1 sender: only the
 * last confirmed id is known. Not ESPHome's publish_tracked(): that copies the
 * payload first, and a long visit might not fit in RAM twice.
 */
inline bool mqtt_publish_confirmed(esphome::mqtt::MQTTClientComponent &client, const char *topic, const char *data,
                                   size_t len, bool retain, uint32_t timeout_ms = 15000) {
  if (!client.is_connected()) return false;
  auto &backend = mqtt_peek::backend(client);
  const int id = esp_mqtt_client_publish(mqtt_peek::handle(backend), topic, data, len, 1, retain);
  if (id <= 0) return false;
  const TickType_t start = xTaskGetTickCount();
  while (mqtt_peek::confirmed(backend) != id) {
    if (!client.is_connected() || xTaskGetTickCount() - start >= pdMS_TO_TICKS(timeout_ms)) return false;
    vTaskDelay(pdMS_TO_TICKS(50));
  }
  return true;
}

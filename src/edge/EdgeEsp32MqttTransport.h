// AgentRuntime Edge device library - ESP32 MQTT transport adapter (Edge Phase 4).
// SPDX-License-Identifier: MIT
//
// The same v1 frames as the WebSocket adapter, carried over MQTT by the ESP-IDF esp-mqtt client that ships inside
// the Arduino-ESP32 core (no extra library; PubSubClient cannot publish QoS 1). Default: MQTT over secure WebSocket
// to wss://router.agentruntime.io/v1/edge/mqtt, verified against the bundled roots (EdgeRootCA.h).
//
//   client id = username = the endpoint id (taken from the key), password = the endpoint key
//   publishes frames on edge/v1/{endpoint_id}/up (QoS 1), subscribes to edge/v1/{endpoint_id}/down (QoS 1)
//   clean session, MQTT keepalive (default 60 s) instead of ping frames: ownsKeepalive() is true
//
// A refused CONNECT is reported like a refused WebSocket handshake: "not authorized", "bad username or password" and
// "identifier rejected" as 401, "server unavailable" as 503. Wi-Fi is the sketch's job, as with the WebSocket adapter.
#pragma once

#if defined(ARDUINO_ARCH_ESP32)

#include <Arduino.h>
#include <mqtt_client.h>

#include <deque>
#include <mutex>
#include <string>

#include "EdgeTransport.h"

class EdgeEsp32MqttTransport : public EdgeTransport {
 public:
  EdgeEsp32MqttTransport();
  ~EdgeEsp32MqttTransport() override;

  // TLS is on by default (wss://, or mqtts:// with useTcp). Off is for a desk conformance server only.
  void useTls(bool on) { _tls = on; }
  // MQTT over TLS directly (mqtts://host:port, for example port 8883) instead of over WebSocket. The path is unused.
  void useTcp(bool on) { _tcp = on; }
  // Trust these root certificates (PEM) instead of the bundled ones. Kept by pointer.
  void setCACert(const char* pem) { _ca = pem; }
  // MQTT keepalive in seconds; the server accepts 30 to 300 (default 60).
  void setKeepalive(uint16_t seconds) { _keepalive = seconds; }

  // `path` is the WebSocket path (AgentRuntimeEdgeMqtt passes /v1/edge/mqtt). The endpoint id and key come from
  // `authorizationHeader` ("Bearer are_<endpoint id>_<secret>").
  bool connect(const char* host, uint16_t port, const char* path, const char* authorizationHeader) override;
  bool connected() override { return _open; }
  bool sendText(const char* data, size_t len) override;
  void poll() override;
  void onText(TextHandler cb, void* ctx) override {
    _onText = cb;
    _textCtx = ctx;
  }
  void onDisconnect(DisconnectHandler cb, void* ctx) override {
    _onDisconnect = cb;
    _discCtx = ctx;
  }
  void close() override;
  bool ownsKeepalive() override { return true; }
  uint32_t millis() override { return ::millis(); }
  uint32_t random32() override { return esp_random(); }

  // Largest frame this adapter receives (the esp-mqtt receive buffer). The server keeps frames to devices under 15 KB.
  static size_t maxReceiveBytes() { return kReceiveBufferBytes; }

 private:
  static const int kReceiveBufferBytes = 16 * 1024;
  static void eventThunk(void* arg, esp_event_base_t base, int32_t id, void* data);
  void onEvent(esp_mqtt_event_handle_t e);
  void destroyClient();

  esp_mqtt_client_handle_t _client = nullptr;
  bool _tls = true;
  bool _tcp = false;
  const char* _ca;
  uint16_t _keepalive = 60;
  std::string _uri, _clientId, _password, _up, _down;

  // Shared with the esp-mqtt task (events arrive there); poll() hands them to the core on the loop() task.
  std::mutex _mu;
  std::deque<std::string> _inbox;
  std::string _partial;
  volatile bool _open = false;    // connected and subscribed to the down topic
  volatile bool _active = false;  // between connect() and the disconnect or close()
  volatile bool _closing = false;
  bool _disconnected = false;     // a disconnect waits for poll() to report it
  int _refusedStatus = 0;         // 401 or 503 from a refused CONNECT, else 0

  TextHandler _onText = nullptr;
  void* _textCtx = nullptr;
  DisconnectHandler _onDisconnect = nullptr;
  void* _discCtx = nullptr;
};

#endif  // ARDUINO_ARCH_ESP32

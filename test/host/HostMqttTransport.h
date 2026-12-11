// A plain mqtt:// (TCP) transport for running the protocol core on a desktop against the conformance server's MQTT
// mode (-mqtt -mqtt-tcp). Test use only: no TLS, MQTT 3.1.1, the same topics, QoS 1 and keepalive as the ESP32
// adapter (EdgeEsp32MqttTransport), which carries the same packets over a secure WebSocket.
#pragma once

#include <stdint.h>

#include <string>

#include "edge/EdgeTransport.h"

class HostMqttTransport : public EdgeTransport {
 public:
  HostMqttTransport();
  ~HostMqttTransport() override;

  void setKeepalive(uint16_t seconds) { _keepalive = seconds; }

  bool connect(const char* host, uint16_t port, const char* path, const char* authorizationHeader) override;
  bool connected() override { return _open; }
  bool sendText(const char* data, size_t len) override;
  void poll() override;
  void onText(TextHandler cb, void* ctx) override {
    _onText = cb;
    _textCtx = ctx;
  }
  void onDisconnect(DisconnectHandler cb, void* ctx) override {
    _onDisc = cb;
    _discCtx = ctx;
  }
  void close() override;
  bool ownsKeepalive() override { return true; }
  uint32_t millis() override;
  uint32_t random32() override;

 private:
  bool sendPacket(uint8_t header, const std::string& body);
  bool sendAll(const char* data, size_t len);
  bool readPacketBlocking(uint8_t& header, std::string& body);
  void handlePacket(uint8_t header, const std::string& body);
  void fail(int status);

  intptr_t _sock = -1;
  bool _open = false;          // CONNACK accepted and the down topic subscribed
  bool _connected = false;     // CONNACK accepted
  int _pendingStatus = -1;     // a failed attempt, reported from poll()
  uint16_t _keepalive = 60;
  uint16_t _nextId = 1;
  uint32_t _lastSend = 0;
  std::string _rx, _up, _down;
  TextHandler _onText = nullptr;
  void* _textCtx = nullptr;
  DisconnectHandler _onDisc = nullptr;
  void* _discCtx = nullptr;
};

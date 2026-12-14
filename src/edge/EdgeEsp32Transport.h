// AgentRuntime Edge device library - ESP32 transport adapter.
// SPDX-License-Identifier: MIT
//
// WiFiClientSecure (mbedTLS) + Links2004 arduinoWebSockets (library "WebSockets" >= 2.4). The key is sent with
// WebSocketsClient::setAuthorization(const char*), which writes "Authorization: <value>" verbatim into the handshake
// (WebSocketsClient.cpp, plainAuthorization). Wi-Fi itself is the sketch's job: connect it before EdgeClient::loop().
#pragma once

#if defined(ARDUINO_ARCH_ESP32)

#include <Arduino.h>
#include <WebSocketsClient.h>

#include <string>

#include "EdgeTransport.h"

// arduinoWebSockets reports no event when the TCP or TLS connect itself fails (connectFailedCb only logs) and would
// retry on every loop(). This subclass exposes the failure time it records, so the adapter can report the failure
// and leave the retry timing to the core.
class EdgeWebSocketsClient : public WebSocketsClient {
 public:
  unsigned long lastConnectionFail() const { return _lastConnectionFail; }
};

class EdgeEsp32Transport : public EdgeTransport {
 public:
  EdgeEsp32Transport();

  // TLS is on by default and verifies the server against the bundled roots (EdgeRootCA.h).
  void useTls(bool on) { _tls = on; }
  // Trust these root certificates (PEM, several may be concatenated) instead of the bundled ones. Kept by pointer.
  void setCACert(const char* pem) { _ca = pem; }
  bool tls() const { return _tls; }
  const char* caCert() const { return _ca; }

  bool connect(const char* host, uint16_t port, const char* path, const char* authorizationHeader) override;
  bool connected() override { return _open; }
  bool sendText(const char* data, size_t len) override;
  void poll() override;
  void onText(TextHandler cb, void* ctx) override {
    _onText = cb;
    _textCtx = ctx;
  }
  // Compact codec sessions (compact protocol spec 3): binary frames.
  bool sendBinary(const uint8_t* data, size_t len) override;
  void onBinary(BinaryHandler cb, void* ctx) override {
    _onBinary = cb;
    _binaryCtx = ctx;
  }
  void onDisconnect(DisconnectHandler cb, void* ctx) override {
    _onDisconnect = cb;
    _discCtx = ctx;
  }
  void close() override;
  uint32_t millis() override { return ::millis(); }
  uint32_t random32() override { return esp_random(); }

  // Largest frame this adapter can receive: arduinoWebSockets drops the connection (1009) above
  // WEBSOCKETS_MAX_DATA_SIZE, 15 KB on ESP32.
  static size_t maxReceiveBytes() { return WEBSOCKETS_MAX_DATA_SIZE; }

 private:
  void handleEvent(WStype_t type, uint8_t* payload, size_t length);

  EdgeWebSocketsClient _ws;
  bool _tls = true;
  const char* _ca;
  bool _active = false;   // between connect() and the disconnect or close()
  bool _open = false;     // handshake done
  bool _closing = false;  // inside close(): do not report the disconnect
  std::string _fragments;
  TextHandler _onText = nullptr;
  void* _textCtx = nullptr;
  BinaryHandler _onBinary = nullptr;
  void* _binaryCtx = nullptr;
  DisconnectHandler _onDisconnect = nullptr;
  void* _discCtx = nullptr;
};

#endif  // ARDUINO_ARCH_ESP32

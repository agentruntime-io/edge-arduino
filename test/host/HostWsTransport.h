// A plain ws:// transport over BSD sockets / Winsock for running the protocol core on a desktop against the
// conformance server. Test use only: no TLS, and the server's Sec-WebSocket-Accept is not verified.
#pragma once

#include <stdint.h>

#include <string>

#include "edge/EdgeTransport.h"

class HostWsTransport : public EdgeTransport {
 public:
  HostWsTransport();
  ~HostWsTransport() override;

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
  uint32_t millis() override;
  uint32_t random32() override;
  uint32_t retryAfterMs() override { return _retryAfterMs; }

 private:
  void parseFrames();
  bool sendFrame(uint8_t opcode, const char* data, size_t len);
  bool sendAll(const char* data, size_t len);
  void fail(int status);

  intptr_t _sock = -1;
  bool _open = false;
  int _pendingStatus = -1;  // a failed attempt, reported from poll()
  uint32_t _retryAfterMs = 0;
  std::string _rx, _fragments;
  TextHandler _onText = nullptr;
  void* _textCtx = nullptr;
  DisconnectHandler _onDisc = nullptr;
  void* _discCtx = nullptr;
};

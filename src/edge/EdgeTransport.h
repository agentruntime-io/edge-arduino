// AgentRuntime Edge device library - transport adapter interface.
// SPDX-License-Identifier: MIT
//
// The protocol core (EdgeClient) talks to the network only through this interface. One adapter exists per network
// stack (ESP32 WiFiClientSecure + arduinoWebSockets ships with the library; the host tests use a socket adapter and a
// fake). To support a new board, implement this interface and run the conformance server (see PORTING.md).
#pragma once

#include <stddef.h>
#include <stdint.h>

class EdgeTransport {
 public:
  // Called by the adapter for every complete text frame received. `data` is valid only during the call and is not
  // NUL-terminated.
  typedef void (*TextHandler)(void* ctx, const char* data, size_t len);

  // Called for every complete binary frame received (a compact codec session, compact protocol spec 3). `data` is
  // valid only during the call.
  typedef void (*BinaryHandler)(void* ctx, const uint8_t* data, size_t len);

  // Called by the adapter when an open connection drops or a connection attempt fails. `httpStatus` is the HTTP
  // status of a refused WebSocket handshake (for example 401 or 503), or 0 when there is none (network error, TLS
  // failure, socket closed after the handshake).
  typedef void (*DisconnectHandler)(void* ctx, int httpStatus);

  virtual ~EdgeTransport() {}

  // Start connecting to wss://host:port/path (or ws:// when the adapter is set up without TLS) and send
  // `Authorization: <authorizationHeader>` with the handshake. The value is the whole header value, for example
  // "Bearer are_ep_..."; the adapter must not add a prefix. Returns false when the attempt could not even start.
  // The attempt may finish later: the core polls connected() and waits for onDisconnect on failure.
  virtual bool connect(const char* host, uint16_t port, const char* path, const char* authorizationHeader) = 0;

  // True once the WebSocket handshake completed and the connection is open.
  virtual bool connected() = 0;

  // Send one text frame. Returns false when it could not be sent.
  virtual bool sendText(const char* data, size_t len) = 0;

  // Send one binary frame (the compact codec). Adapters that carry only text return false.
  virtual bool sendBinary(const uint8_t* data, size_t len) {
    (void)data, (void)len;
    return false;
  }
  virtual void onBinary(BinaryHandler cb, void* ctx) { (void)cb, (void)ctx; }

  // Do network work and deliver received frames and disconnects through the handlers. Called from EdgeClient::loop().
  virtual void poll() = 0;

  virtual void onText(TextHandler cb, void* ctx) = 0;
  virtual void onDisconnect(DisconnectHandler cb, void* ctx) = 0;

  // Close the connection, if any. Must not call the disconnect handler. Frames already accepted by sendText() should
  // still reach the server (the sleep frame is sent just before close()).
  virtual void close() = 0;

  // The Retry-After of the last refused handshake (503 from a draining router), in milliseconds; 0 when it had none
  // or the adapter cannot read response headers. The core then waits min(Retry-After, 60 s) instead of its backoff.
  virtual uint32_t retryAfterMs() { return 0; }

  // True when the transport keeps the connection alive itself and notices a dead server (MQTT keepalive). The core
  // then does not reconnect after 90 s without a frame: the server sends no pings on such a transport.
  virtual bool ownsKeepalive() { return false; }

  // Milliseconds from a monotonic clock (Arduino millis()). Wraps around after about 49 days; the core uses unsigned
  // differences only.
  virtual uint32_t millis() = 0;

  // A random 32-bit number for reconnect jitter and event keys. The default is a weak generator seeded from the
  // clock; adapters with a hardware generator (esp_random) should override it.
  virtual uint32_t random32() {
    _seed ^= millis() + 0x9E3779B9u;
    _seed ^= _seed << 13;
    _seed ^= _seed >> 17;
    _seed ^= _seed << 5;
    return _seed;
  }

 private:
  uint32_t _seed = 0x2545F491u;
};

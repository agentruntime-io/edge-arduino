// AgentRuntime Edge device library - Raspberry Pi Pico W / Pico 2 W transport adapter.
// SPDX-License-Identifier: MIT
//
// Arduino-Pico core (Earle Philhower) + Links2004 arduinoWebSockets (library "WebSockets" >= 2.4), which uses the
// core's BearSSL WiFiClientSecure on RP2040 and RP2350. The key is sent with WebSocketsClient::setAuthorization, which
// writes "Authorization: <value>" verbatim into the handshake. Wi-Fi itself is the sketch's job: connect it before
// EdgeClient::loop().
//
// Differences from the ESP32 adapter:
// - BearSSL checks certificate dates, so the board needs the time before the first TLS connect. The adapter starts
//   NTP and waits up to 10 s (without blocking loop()); if no answer comes, it sets the clock to the firmware's build
//   time and logs that (and keeps asking NTP on later connects). Command expiry (ttl_ms) stays relative.
// - The pinned roots are parsed once into BearSSL trust anchors and reused on every reconnect.
// - Random numbers come from the chip's hardware generator (rp2040.hwrand32()).
// - Frames are capped at 16 KB by default on RP2040 (EDGE_MAX_FRAME_BYTES in EdgeClient.h).
#pragma once

#if defined(ARDUINO_ARCH_RP2040)

#include <Arduino.h>
#include <WebSocketsClient.h>

#include <string>

#include "EdgeTransport.h"

// arduinoWebSockets reports no event when the TCP or TLS connect itself fails (connectFailedCb only logs) and would
// retry on every loop(). This subclass exposes the failure time it records, so the adapter can report the failure
// and leave the retry timing to the core.
class EdgePicoWebSocketsClient : public WebSocketsClient {
 public:
  unsigned long lastConnectionFail() const { return _lastConnectionFail; }
};

class EdgePicoTransport : public EdgeTransport {
 public:
  // Where the clock came from before the last TLS connect.
  enum class ClockSource { None, AlreadySet, Ntp, BuildTime };

  EdgePicoTransport();
  ~EdgePicoTransport() override;

  // TLS is on by default and verifies the server against the bundled roots (EdgeRootCA.h).
  void useTls(bool on) { _tls = on; }
  // Trust these root certificates (PEM, several may be concatenated) instead of the bundled ones. Kept by pointer;
  // parsed on the next connect.
  void setCACert(const char* pem);
  // NTP servers used to set the clock before the first TLS connect (default pool.ntp.org, time.nist.gov). Kept by
  // pointer. The wait is capped at ntpTimeoutMs (default 10 s); after that the build time is used.
  void setNtpServers(const char* primary, const char* secondary = nullptr) {
    _ntp1 = primary;
    _ntp2 = secondary;
  }
  void setNtpTimeoutMs(uint32_t ms) { _ntpTimeoutMs = ms; }
  ClockSource clockSource() const { return _clockSource; }
  static const char* clockSourceName(ClockSource s);
  void setLogger(void (*log)(const char* line)) { _log = log; }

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
  uint32_t random32() override { return rp2040.hwrand32(); }

  // Largest frame this adapter can receive: arduinoWebSockets drops the connection (1009) above
  // WEBSOCKETS_MAX_DATA_SIZE, 15 KB on RP2040.
  static size_t maxReceiveBytes() { return WEBSOCKETS_MAX_DATA_SIZE; }

  // Seconds since 1970 (UTC) of the firmware's build, from __DATE__ and __TIME__ (taken as UTC). The fallback clock.
  static uint32_t buildTime();

 private:
  enum class Stage { Idle, WaitClock, Running };
  bool clockSet() const;
  void startNtp();
  void startSocket();
  void handleEvent(WStype_t type, uint8_t* payload, size_t length);
  void log(const char* fmt, ...);

  EdgePicoWebSocketsClient _ws;
  bool _tls = true;
  const char* _ca;
  BearSSL::X509List* _anchors = nullptr;  // parsed from _ca, reused on every connect
  const char* _anchorsFrom = nullptr;     // the PEM _anchors was parsed from
  const char* _ntp1 = "pool.ntp.org";
  const char* _ntp2 = "time.nist.gov";
  uint32_t _ntpTimeoutMs = 10000;
  bool _ntpStarted = false;
  uint32_t _clockWaitFrom = 0;
  ClockSource _clockSource = ClockSource::None;
  std::string _host, _path, _auth;
  uint16_t _port = 443;
  Stage _stage = Stage::Idle;  // Idle: no attempt; WaitClock: waiting for NTP; Running: socket driven by poll()
  bool _open = false;          // handshake done
  bool _closing = false;       // inside close(): do not report the disconnect
  std::string _fragments;
  TextHandler _onText = nullptr;
  void* _textCtx = nullptr;
  BinaryHandler _onBinary = nullptr;
  void* _binaryCtx = nullptr;
  DisconnectHandler _onDisconnect = nullptr;
  void* _discCtx = nullptr;
  void (*_log)(const char*) = nullptr;
};

#endif  // ARDUINO_ARCH_RP2040

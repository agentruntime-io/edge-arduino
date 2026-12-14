// A scriptable transport for host tests: a hand-set clock and random value, recorded frames, injected frames and
// disconnects.
#pragma once

#include <string>
#include <vector>

#include "edge/EdgeTransport.h"

struct FakeTransport : public EdgeTransport {
  uint32_t now = 1000;
  uint32_t rnd = 0;
  int connectCalls = 0;
  int closeCalls = 0;
  bool connectResult = true;
  bool isOpen = false;
  std::string host, path, auth;
  uint16_t port = 0;
  std::vector<std::string> sent;
  std::vector<std::string> sentBin;  // binary frames (compact codec)
  std::vector<uint32_t> connectTimes;

  TextHandler th = nullptr;
  void* tctx = nullptr;
  BinaryHandler bh = nullptr;
  void* bctx = nullptr;
  DisconnectHandler dh = nullptr;
  void* dctx = nullptr;

  bool connect(const char* h, uint16_t p, const char* pa, const char* a) override {
    ++connectCalls;
    connectTimes.push_back(now);
    host = h;
    port = p;
    path = pa;
    auth = a;
    return connectResult;
  }
  bool connected() override { return isOpen; }
  bool sendText(const char* data, size_t len) override {
    if (!isOpen) return false;
    sent.emplace_back(data, len);
    return true;
  }
  bool sendBinary(const uint8_t* data, size_t len) override {
    if (!isOpen) return false;
    sentBin.emplace_back(reinterpret_cast<const char*>(data), len);
    return true;
  }
  void onBinary(BinaryHandler cb, void* ctx) override {
    bh = cb;
    bctx = ctx;
  }
  void poll() override {}
  void onText(TextHandler cb, void* ctx) override {
    th = cb;
    tctx = ctx;
  }
  void onDisconnect(DisconnectHandler cb, void* ctx) override {
    dh = cb;
    dctx = ctx;
  }
  void close() override {
    ++closeCalls;
    isOpen = false;
  }
  uint32_t millis() override { return now; }
  bool ownsKeepaliveFlag = false;  // act like an MQTT transport
  bool ownsKeepalive() override { return ownsKeepaliveFlag; }
  uint32_t random32() override { return rnd; }
  uint32_t retryAfter = 0;  // Retry-After of the next refused handshake
  uint32_t retryAfterMs() override { return retryAfter; }

  // Test helpers.
  void open() { isOpen = true; }
  void refuse(int httpStatus) { dh(dctx, httpStatus); }
  void drop() {
    isOpen = false;
    dh(dctx, 0);
  }
  void recv(const std::string& s) { th(tctx, s.data(), s.size()); }
  void recvBin(const std::string& s) { bh(bctx, reinterpret_cast<const uint8_t*>(s.data()), s.size()); }
  std::string lastBin() const { return sentBin.empty() ? "" : sentBin.back(); }
  std::string last() const { return sent.empty() ? "" : sent.back(); }
};

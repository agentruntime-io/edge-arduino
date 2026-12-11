// AgentRuntime Edge device library - ESP32 key store (NVS) and HTTPS client for provisioning.
// SPDX-License-Identifier: MIT
#pragma once

#if defined(ARDUINO_ARCH_ESP32)

#include <Arduino.h>

#include <string>

#include "EdgeHttpClient.h"
#include "EdgeKeyStore.h"

// Keeps the keys in NVS (the Preferences library), namespace "ar_edge", keys "key" (Current) and "key_next" (Next).
// NVS is not encrypted unless the board's flash and NVS encryption are on: a stolen board can be read out. For
// production fleets turn on flash encryption with NVS encryption (see README, "Hardening").
class EdgeNvsKeyStore : public EdgeKeyStore {
 public:
  explicit EdgeNvsKeyStore(const char* nvsNamespace = "ar_edge") : _ns(nvsNamespace) {}
  bool load(Slot slot, std::string& key) override;
  bool save(Slot slot, const char* key) override;
  bool erase(Slot slot) override;

 private:
  const char* _ns;
};

// HTTPS POST with WiFiClientSecure, trusting the bundled roots (EdgeRootCA.h) or setCACert().
class EdgeEsp32Http : public EdgeHttpClient {
 public:
  void useTls(bool on) { _tls = on; }
  void setCACert(const char* pem) { _ca = pem; }
  void setTimeoutMs(uint32_t ms) { _timeoutMs = ms; }
  bool postJson(const char* host, uint16_t port, const char* path, const char* authorization, const char* body,
                int& status, std::string& response) override;

 private:
  bool _tls = true;
  const char* _ca = nullptr;
  uint32_t _timeoutMs = 15000;
};

// The board's hardware id for provisioning: its factory (eFuse) MAC as "AA:BB:CC:DD:EE:FF". Not a secret.
std::string edgeEsp32HardwareId();

#endif  // ARDUINO_ARCH_ESP32

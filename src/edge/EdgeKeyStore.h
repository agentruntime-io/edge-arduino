// AgentRuntime Edge device library - where the endpoint key is kept.
// SPDX-License-Identifier: MIT
//
// A board that provisions itself (EdgeClient::beginProvisioned) gets its own endpoint key once and must keep it across
// restarts. Two slots: Current is the key the board connects with; Next is for key rotation (a new key delivered over
// the live connection is written here before the old one is given up). On ESP32 the library uses EdgeNvsKeyStore
// (EdgeEsp32Provisioning.h); other boards implement this interface on their own flash, EEPROM or file system.
#pragma once

#include <stdint.h>

#include <string>

class EdgeKeyStore {
 public:
  enum Slot : uint8_t { Current = 0, Next = 1 };

  virtual ~EdgeKeyStore() {}
  // The key in `slot`; false when the slot is empty or cannot be read.
  virtual bool load(Slot slot, std::string& key) = 0;
  // Store `key` in `slot`. Return true only once it is committed (survives a power cut).
  virtual bool save(Slot slot, const char* key) = 0;
  // Empty `slot`. True when it is empty afterwards.
  virtual bool erase(Slot slot) = 0;
};

// Keeps the keys in RAM: for tests, and for boards that get their key another way on every boot.
class EdgeMemoryKeyStore : public EdgeKeyStore {
 public:
  bool load(Slot slot, std::string& key) override {
    if (slot > Next || _keys[slot].empty()) return false;
    key = _keys[slot];
    return true;
  }
  bool save(Slot slot, const char* key) override {
    if (slot > Next || !key || !*key || failSaves) return false;
    _keys[slot] = key;
    ++saves;
    return true;
  }
  bool erase(Slot slot) override {
    if (slot > Next) return false;
    _keys[slot].clear();
    return true;
  }
  // Test hooks.
  bool failSaves = false;
  int saves = 0;

 private:
  std::string _keys[2];
};

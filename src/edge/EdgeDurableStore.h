// AgentRuntime Edge device library - where the command journal and the event outbox are kept.
// SPDX-License-Identifier: MIT
//
// The reliability parts of protocol v2 (a persistent command journal and an acknowledged event outbox) keep a few
// small records across restarts. A store holds:
//   - the journal header (the journal id and the device generation),
//   - journal slots 0-63 and outbox slots 0-63, each one record of at most kMaxRecordBytes,
//   - two counters: 0 is the boot counter, 1 is free for the sketch.
// Every save and erase returns true only once it is committed (survives a power cut).
//
// Stores that ship with the library: EdgeNvsStore (ESP32 NVS, the ESP32 default), EdgeFileStore (LittleFS on ESP32 or
// RP2040, opt-in), EdgeMemoryStore (RAM: not persistent, so the board announces no journal and no persistent outbox).
// Other boards implement this interface on their own flash, EEPROM or file system (PORTING.md).
#pragma once

#include <stdint.h>

#include <string>

class EdgeDurableStore {
 public:
  enum Area : uint8_t { Journal = 0, Outbox = 1 };
  enum Counter : uint8_t { BootCounter = 0, UserCounter = 1 };
  static constexpr uint8_t kMaxSlots = 64;
  static constexpr size_t kMaxRecordBytes = 320;  // a slot's record; the library keeps its records at 256 bytes or less

  virtual ~EdgeDurableStore() {}
  // True when records survive a restart. A store that is not persistent gives no journal and no persistent outbox.
  virtual bool persistent() const = 0;
  // A file store (LittleFS, a directory): more slots and a larger flash write budget than NVS (section 5.2).
  virtual bool fileStore() const { return false; }
  // Opens the store (mounts, creates directories). Called once from EdgeClient::begin(). False: the store is not
  // usable this boot (the board announces no journal and no persistent outbox, and storage health says
  // storage_failed).
  virtual bool open() { return true; }

  virtual bool loadHeader(std::string& out) = 0;
  virtual bool saveHeader(const std::string& data) = 0;
  // The record in `slot`; false when the slot is empty or cannot be read.
  virtual bool loadSlot(Area area, uint8_t slot, std::string& out) = 0;
  virtual bool saveSlot(Area area, uint8_t slot, const std::string& data) = 0;
  // Empty `slot`. True when it is empty afterwards.
  virtual bool eraseSlot(Area area, uint8_t slot) = 0;
  virtual bool loadCounter(Counter c, uint32_t& value) = 0;
  virtual bool saveCounter(Counter c, uint32_t value) = 0;
  // Erases everything this store holds (factory reset). The next begin() starts a new journal and generation.
  virtual bool wipe() = 0;
};

// Keeps everything in RAM: for tests, and the default on boards without a file system. Not persistent.
class EdgeMemoryStore : public EdgeDurableStore {
 public:
  bool persistent() const override { return false; }
  bool loadHeader(std::string& out) override {
    if (_header.empty()) return false;
    out = _header;
    return true;
  }
  bool saveHeader(const std::string& data) override {
    _header = data;
    return true;
  }
  bool loadSlot(Area area, uint8_t slot, std::string& out) override {
    if (slot >= kMaxSlots || _slots[area][slot].empty()) return false;
    out = _slots[area][slot];
    return true;
  }
  bool saveSlot(Area area, uint8_t slot, const std::string& data) override {
    if (slot >= kMaxSlots || data.size() > kMaxRecordBytes) return false;
    _slots[area][slot] = data;
    return true;
  }
  bool eraseSlot(Area area, uint8_t slot) override {
    if (slot >= kMaxSlots) return false;
    _slots[area][slot].clear();
    return true;
  }
  bool loadCounter(Counter c, uint32_t& value) override {
    if (c > UserCounter || !_haveCounter[c]) return false;
    value = _counters[c];
    return true;
  }
  bool saveCounter(Counter c, uint32_t value) override {
    if (c > UserCounter) return false;
    _counters[c] = value;
    _haveCounter[c] = true;
    return true;
  }
  bool wipe() override {
    _header.clear();
    for (auto& a : _slots)
      for (auto& s : a) s.clear();
    _haveCounter[0] = _haveCounter[1] = false;
    return true;
  }

 private:
  std::string _header;
  std::string _slots[2][kMaxSlots];
  uint32_t _counters[2] = {0, 0};
  bool _haveCounter[2] = {false, false};
};

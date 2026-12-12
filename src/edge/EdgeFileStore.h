// AgentRuntime Edge device library - the command journal and the event outbox on a file system (LittleFS).
// SPDX-License-Identifier: MIT
#pragma once

#if defined(ARDUINO_ARCH_ESP32) || defined(ARDUINO_ARCH_RP2040) || defined(ARDUINO_ARCH_ESP8266)

#include <FS.h>

#include "EdgeDurableStore.h"

// Files in one directory of an Arduino file system: "jh" (journal header), "j0".."j63" (journal), "o0".."o63"
// (outbox), "c0" and "c1" (counters). Each write goes to "<name>.tmp" and is renamed over the record, so a power cut
// leaves the old or the new record (LittleFS is copy-on-write). A file store gets 16 journal slots, 64 persistent
// outbox slots and a flash write budget of 1200 an hour (burst 60).
//
// Mount the file system first (LittleFS.begin()); the library never formats it. On ESP32 the default partition
// table's "spiffs" partition (1.375 MB) holds LittleFS. On RP2040 (Pico W, Pico 2 W) pick a "Flash Size" with FS in
// the board menu; without a file system the board has no journal (see README, "Reliability"). On ESP8266 the 4 MB
// boards' default Flash Size (NodeMCU: "4MB (FS:2MB OTA:~1019KB)") has a 2 MB FS; there a file store gets 8 journal
// slots and 16 persistent outbox slots by default (RAM is short, see EdgeClient::setJournalSlots).
class EdgeFileStore : public EdgeDurableStore {
 public:
  explicit EdgeFileStore(fs::FS& fs, const char* dir = "/edge") : _fs(fs), _dir(dir ? dir : "/edge") {}
  bool persistent() const override { return _ok; }
  bool fileStore() const override { return true; }
  bool open() override;
  bool loadHeader(std::string& out) override { return read("jh", out); }
  bool saveHeader(const std::string& data) override { return write("jh", data); }
  bool loadSlot(Area area, uint8_t slot, std::string& out) override;
  bool saveSlot(Area area, uint8_t slot, const std::string& data) override;
  bool eraseSlot(Area area, uint8_t slot) override;
  bool loadCounter(Counter c, uint32_t& value) override;
  bool saveCounter(Counter c, uint32_t value) override;
  bool wipe() override;

 private:
  std::string path(const char* name) const { return _dir + "/" + name; }
  bool read(const char* name, std::string& out);
  bool write(const char* name, const std::string& data);
  fs::FS& _fs;
  std::string _dir;
  bool _ok = false;
};

#endif

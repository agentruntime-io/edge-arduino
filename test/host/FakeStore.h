// A persistent EdgeDurableStore in RAM for host tests: it survives "reboots" (a new EdgeClient given the same store),
// counts writes, and fails on request: every write, the next N writes, or the write after K more succeed (a power
// cut or flash failure in the middle of a commit leaves the old content).
#pragma once

#include <map>
#include <string>

#include "edge/EdgeDurableStore.h"

struct FakeStore : public EdgeDurableStore {
  bool file = false;         // act like a file store (more slots, larger budget)
  bool openOk = true;
  bool failAll = false;      // every write fails
  int failNext = 0;          // the next N writes fail
  int failAfter = -1;        // >= 0: after this many more successful writes, writes fail (failAll)
  int writes = 0, erases = 0, failures = 0;
  std::string header;
  std::map<int, std::string> slots;  // key: area * 100 + slot
  std::map<int, uint32_t> counters;

  bool persistent() const override { return true; }
  bool fileStore() const override { return file; }
  bool open() override { return openOk; }
  bool loadHeader(std::string& out) override {
    if (header.empty()) return false;
    out = header;
    return true;
  }
  bool saveHeader(const std::string& data) override {
    if (!write()) return false;
    header = data;
    return true;
  }
  bool loadSlot(Area area, uint8_t slot, std::string& out) override {
    auto it = slots.find(area * 100 + slot);
    if (it == slots.end()) return false;
    out = it->second;
    return true;
  }
  bool saveSlot(Area area, uint8_t slot, const std::string& data) override {
    if (slot >= kMaxSlots || data.size() > kMaxRecordBytes || !write()) return false;
    slots[area * 100 + slot] = data;
    return true;
  }
  bool eraseSlot(Area area, uint8_t slot) override {
    if (!write()) return false;
    ++erases;
    slots.erase(area * 100 + slot);
    return true;
  }
  bool loadCounter(Counter c, uint32_t& value) override {
    auto it = counters.find(c);
    if (it == counters.end()) return false;
    value = it->second;
    return true;
  }
  bool saveCounter(Counter c, uint32_t value) override {
    if (!write()) return false;
    counters[c] = value;
    return true;
  }
  bool wipe() override {
    header.clear();
    slots.clear();
    counters.clear();
    return true;
  }
  size_t used(Area area) const {
    size_t n = 0;
    for (auto& kv : slots)
      if (kv.first / 100 == area) ++n;
    return n;
  }

 private:
  bool write() {
    if (failAfter == 0) failAll = true;
    if (failAfter > 0) --failAfter;
    if (failAll || failNext > 0) {
      if (failNext > 0) --failNext;
      ++failures;
      return false;
    }
    ++writes;
    return true;
  }
};

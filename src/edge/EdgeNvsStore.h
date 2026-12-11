// AgentRuntime Edge device library - the command journal and the event outbox in ESP32 NVS.
// SPDX-License-Identifier: MIT
#pragma once

#if defined(ARDUINO_ARCH_ESP32)

#include "EdgeDurableStore.h"

// NVS (the Preferences library): namespace "edge_j" holds the journal header ("h") and journal slots ("s0".."s63"),
// "edge_o" the outbox slots, "edge" the counters ("boot", "user"). Each put commits (nvs_commit), so a power cut
// leaves the old or the new record. The ESP32 default store of AgentRuntimeEdge: 8 journal slots, 16 persistent
// outbox slots, a flash write budget of 60 an hour (burst 20). NVS lives in the default 20 KB "nvs" partition.
class EdgeNvsStore : public EdgeDurableStore {
 public:
  bool persistent() const override { return true; }
  bool open() override;
  bool loadHeader(std::string& out) override;
  bool saveHeader(const std::string& data) override;
  bool loadSlot(Area area, uint8_t slot, std::string& out) override;
  bool saveSlot(Area area, uint8_t slot, const std::string& data) override;
  bool eraseSlot(Area area, uint8_t slot) override;
  bool loadCounter(Counter c, uint32_t& value) override;
  bool saveCounter(Counter c, uint32_t value) override;
  bool wipe() override;
};

#endif  // ARDUINO_ARCH_ESP32

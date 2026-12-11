// AgentRuntime Edge device library - the command journal and the event outbox in ESP32 NVS.
// SPDX-License-Identifier: MIT
#if defined(ARDUINO_ARCH_ESP32)

#include "EdgeNvsStore.h"

#include <Preferences.h>
#include <stdio.h>

namespace {

const char* const kJournalNs = "edge_j";
const char* const kOutboxNs = "edge_o";
const char* const kCounterNs = "edge";

const char* areaNs(EdgeDurableStore::Area a) { return a == EdgeDurableStore::Journal ? kJournalNs : kOutboxNs; }

bool readBlob(const char* ns, const char* key, std::string& out) {
  Preferences p;
  if (!p.begin(ns, true)) return false;  // read-only; fails while the namespace does not exist
  bool ok = false;
  if (p.isKey(key)) {
    size_t n = p.getBytesLength(key);
    if (n > 0 && n <= EdgeDurableStore::kMaxRecordBytes) {
      out.resize(n);
      ok = p.getBytes(key, &out[0], n) == n;
    }
  }
  p.end();
  return ok;
}

bool writeBlob(const char* ns, const char* key, const std::string& data) {
  Preferences p;
  if (!p.begin(ns, false)) return false;
  size_t n = p.putBytes(key, data.data(), data.size());  // nvs_set_blob + nvs_commit
  p.end();
  return n == data.size();
}

}  // namespace

bool EdgeNvsStore::open() {
  Preferences p;
  bool ok = p.begin(kCounterNs, false);  // creates the namespace: NVS is initialised and writable
  p.end();
  return ok;
}

bool EdgeNvsStore::loadHeader(std::string& out) { return readBlob(kJournalNs, "h", out); }
bool EdgeNvsStore::saveHeader(const std::string& data) { return writeBlob(kJournalNs, "h", data); }

bool EdgeNvsStore::loadSlot(Area area, uint8_t slot, std::string& out) {
  if (slot >= kMaxSlots) return false;
  char key[6];
  snprintf(key, sizeof key, "s%u", (unsigned)slot);
  return readBlob(areaNs(area), key, out);
}

bool EdgeNvsStore::saveSlot(Area area, uint8_t slot, const std::string& data) {
  if (slot >= kMaxSlots || data.empty() || data.size() > kMaxRecordBytes) return false;
  char key[6];
  snprintf(key, sizeof key, "s%u", (unsigned)slot);
  return writeBlob(areaNs(area), key, data);
}

bool EdgeNvsStore::eraseSlot(Area area, uint8_t slot) {
  if (slot >= kMaxSlots) return false;
  char key[6];
  snprintf(key, sizeof key, "s%u", (unsigned)slot);
  Preferences p;
  if (!p.begin(areaNs(area), false)) return false;
  if (p.isKey(key)) p.remove(key);
  bool gone = !p.isKey(key);
  p.end();
  return gone;
}

bool EdgeNvsStore::loadCounter(Counter c, uint32_t& value) {
  Preferences p;
  if (!p.begin(kCounterNs, true)) return false;
  const char* key = c == BootCounter ? "boot" : "user";
  bool ok = p.isKey(key);
  if (ok) value = p.getULong(key, 0);
  p.end();
  return ok;
}

bool EdgeNvsStore::saveCounter(Counter c, uint32_t value) {
  Preferences p;
  if (!p.begin(kCounterNs, false)) return false;
  size_t n = p.putULong(c == BootCounter ? "boot" : "user", value);
  p.end();
  return n == sizeof(uint32_t);
}

bool EdgeNvsStore::wipe() {
  bool ok = true;
  for (const char* ns : {kJournalNs, kOutboxNs, kCounterNs}) {
    Preferences p;
    if (p.begin(ns, false)) {
      ok = p.clear() && ok;
      p.end();
    }
  }
  return ok;
}

#endif  // ARDUINO_ARCH_ESP32

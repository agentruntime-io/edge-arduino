// AgentRuntime Edge device library - the command journal and the event outbox on a file system (LittleFS).
// SPDX-License-Identifier: MIT
#if defined(ARDUINO_ARCH_ESP32) || defined(ARDUINO_ARCH_RP2040) || defined(ARDUINO_ARCH_ESP8266)

#include "EdgeFileStore.h"

#include <stdio.h>
#include <stdlib.h>

namespace {

void slotName(char* buf, size_t n, EdgeDurableStore::Area area, uint8_t slot) {
  snprintf(buf, n, "%c%u", area == EdgeDurableStore::Journal ? 'j' : 'o', (unsigned)slot);
}

}  // namespace

bool EdgeFileStore::open() {
  if (!_fs.exists(_dir.c_str())) _fs.mkdir(_dir.c_str());
  _ok = _fs.exists(_dir.c_str());
  return _ok;
}

bool EdgeFileStore::read(const char* name, std::string& out) {
  if (!_ok) return false;
  std::string p = path(name);
  if (!_fs.exists(p.c_str())) return false;
  fs::File f = _fs.open(p.c_str(), "r");
  if (!f) return false;
  size_t n = f.size();
  if (n == 0 || n > kMaxRecordBytes) {
    f.close();
    return false;
  }
  out.resize(n);
  size_t got = f.read(reinterpret_cast<uint8_t*>(&out[0]), n);
  f.close();
  return got == n;
}

bool EdgeFileStore::write(const char* name, const std::string& data) {
  if (!_ok) return false;
  std::string p = path(name), tmp = p + ".tmp";
  fs::File f = _fs.open(tmp.c_str(), "w");
  if (!f) return false;
  size_t n = f.write(reinterpret_cast<const uint8_t*>(data.data()), data.size());
  f.close();
  if (n != data.size()) {
    _fs.remove(tmp.c_str());
    return false;
  }
  if (_fs.rename(tmp.c_str(), p.c_str())) return true;
  // A file system whose rename does not replace: remove, then rename (the record is briefly absent).
  _fs.remove(p.c_str());
  return _fs.rename(tmp.c_str(), p.c_str());
}

bool EdgeFileStore::loadSlot(Area area, uint8_t slot, std::string& out) {
  if (slot >= kMaxSlots) return false;
  char n[6];
  slotName(n, sizeof n, area, slot);
  return read(n, out);
}

bool EdgeFileStore::saveSlot(Area area, uint8_t slot, const std::string& data) {
  if (slot >= kMaxSlots || data.empty() || data.size() > kMaxRecordBytes) return false;
  char n[6];
  slotName(n, sizeof n, area, slot);
  return write(n, data);
}

bool EdgeFileStore::eraseSlot(Area area, uint8_t slot) {
  if (!_ok || slot >= kMaxSlots) return false;
  char n[6];
  slotName(n, sizeof n, area, slot);
  std::string p = path(n);
  if (_fs.exists(p.c_str())) _fs.remove(p.c_str());
  return !_fs.exists(p.c_str());
}

bool EdgeFileStore::loadCounter(Counter c, uint32_t& value) {
  std::string s;
  if (!read(c == BootCounter ? "c0" : "c1", s)) return false;
  value = (uint32_t)strtoul(s.c_str(), nullptr, 10);
  return true;
}

bool EdgeFileStore::saveCounter(Counter c, uint32_t value) {
  char buf[12];
  snprintf(buf, sizeof buf, "%lu", (unsigned long)value);
  return write(c == BootCounter ? "c0" : "c1", buf);
}

bool EdgeFileStore::wipe() {
  if (!_ok) return false;
  char n[6];
  for (uint8_t i = 0; i < kMaxSlots; ++i) {
    slotName(n, sizeof n, Journal, i);
    _fs.remove(path(n).c_str());
    slotName(n, sizeof n, Outbox, i);
    _fs.remove(path(n).c_str());
  }
  for (const char* f : {"jh", "c0", "c1"}) _fs.remove(path(f).c_str());
  return true;
}

#endif

// An EdgeDurableStore in a directory on the desktop, like LittleFS on a board: the header in "jh", journal slots in
// "j0".."j63", outbox slots in "o0".."o63", the counters in "c0" and "c1". Each write goes to a temp file and is
// renamed over the old one, so a crash leaves the old or the new record, never half of one. The conformance client
// keeps it across restarts (--store DIR). failWrites makes every write fail (the conformance store_fault command).
#pragma once

#include <stdio.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "edge/EdgeDurableStore.h"

class HostFileStore : public EdgeDurableStore {
 public:
  explicit HostFileStore(const std::string& dir) : _dir(dir) {}
  bool failWrites = false;

  bool persistent() const override { return true; }
  bool fileStore() const override { return true; }
  bool open() override {
    std::error_code ec;
    std::filesystem::create_directories(_dir, ec);
    return std::filesystem::is_directory(_dir, ec);
  }
  bool loadHeader(std::string& out) override { return read("jh", out); }
  bool saveHeader(const std::string& data) override { return write("jh", data); }
  bool loadSlot(Area area, uint8_t slot, std::string& out) override { return read(name(area, slot), out); }
  bool saveSlot(Area area, uint8_t slot, const std::string& data) override {
    if (slot >= kMaxSlots || data.size() > kMaxRecordBytes) return false;
    return write(name(area, slot), data);
  }
  bool eraseSlot(Area area, uint8_t slot) override {
    if (failWrites) return false;
    std::error_code ec;
    std::filesystem::remove(path(name(area, slot)), ec);
    return !std::filesystem::exists(path(name(area, slot)), ec);
  }
  bool loadCounter(Counter c, uint32_t& value) override {
    std::string s;
    if (!read(c == BootCounter ? "c0" : "c1", s) || s.empty()) return false;
    value = (uint32_t)strtoul(s.c_str(), nullptr, 10);
    return true;
  }
  bool saveCounter(Counter c, uint32_t value) override { return write(c == BootCounter ? "c0" : "c1", std::to_string(value)); }
  bool wipe() override {
    std::error_code ec;
    std::filesystem::remove_all(_dir, ec);
    return open();
  }

 private:
  static std::string name(Area area, uint8_t slot) { return std::string(area == Journal ? "j" : "o") + std::to_string(slot); }
  std::string path(const std::string& n) const { return _dir + "/" + n; }
  bool read(const std::string& n, std::string& out) {
    std::ifstream f(path(n), std::ios::binary);
    if (!f) return false;
    std::stringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
  }
  bool write(const std::string& n, const std::string& data) {
    if (failWrites) return false;
    std::string tmp = path(n) + ".tmp";
    {
      std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
      if (!f) return false;
      f.write(data.data(), (std::streamsize)data.size());
      f.flush();
      if (!f) return false;
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path(n), ec);
    return !ec;
  }
  std::string _dir;
};

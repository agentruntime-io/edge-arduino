// A scriptable EdgeOtaPlatform for host tests: an in-memory store and flash slots, a boot partition that changes on
// restart(), and a download that serves an image with Range and can drop, stall, refuse or ignore Range.
#pragma once

#include <string.h>

#include <map>
#include <string>
#include <vector>

#include "edge/EdgeOta.h"

struct FakeOtaPlatform : public EdgeOtaPlatform {
  // Board
  std::string targetName = "esp32";
  uint32_t slot = 1310720;
  uint32_t heap = 200000;
  std::map<std::string, std::string> store;
  std::string running = "app0", boot = "app0";
  bool pending = false;  // bootloader rollback: the running image waits for confirmation
  int markValidCalls = 0, restarts = 0, rollbacks = 0;
  std::string rolledBackTo;
  // Flash
  std::vector<uint8_t> written;
  bool writing = false, ended = false;
  int aborts = 0;
  bool failBegin = false, failWrite = false, failEnd = false, failActivate = false, failSave = false;
  // Download
  std::vector<uint8_t> image;
  std::string shaHeader;
  int answerStatus = 0;   // 0: 200, or 206 for a Range request
  bool ignoreRange = false;
  bool noAnswer = false;  // every open fails
  int64_t dropAt = -1;    // the connection closes once when this byte is reached
  int64_t stallAt = -1;   // reads return 0 from this byte until cleared
  size_t chunk = 7;
  std::vector<uint32_t> opens;
  std::vector<std::string> openPaths, openAuth;
  bool open = false;
  size_t pos = 0;

  std::string other() const { return running == "app0" ? "app1" : "app0"; }
  // Power on into the boot partition.
  void reboot() {
    running = boot;
    pending = false;
  }

  const char* target() override { return targetName.c_str(); }
  uint32_t slotBytes() override { return slot; }
  uint32_t freeHeap() override { return heap; }
  bool load(const char* key, std::string& value) override {
    auto it = store.find(key);
    if (it == store.end()) return false;
    value = it->second;
    return true;
  }
  bool save(const char* key, const std::string& value) override {
    if (failSave) return false;
    store[key] = value;
    return true;
  }
  bool erase(const char* key) override {
    store.erase(key);
    return true;
  }
  bool beginImage(uint32_t size) override {
    if (failBegin || size > slot) return false;
    written.clear();
    writing = true;
    ended = false;
    return true;
  }
  bool writeImage(const uint8_t* data, size_t len) override {
    if (!writing || failWrite) return false;
    written.insert(written.end(), data, data + len);
    return true;
  }
  bool endImage() override {
    writing = false;
    ended = !failEnd;
    return ended;
  }
  void abortImage() override {
    writing = false;
    ++aborts;
  }
  bool activateImage() override {
    if (failActivate || !ended) return false;
    boot = other();
    return true;
  }
  std::string runningSlot() override { return running; }
  std::string updateSlot() override { return other(); }
  bool pendingVerify() override { return pending; }
  void markValid() override {
    ++markValidCalls;
    pending = false;
  }
  void rollback(const std::string& previousSlot) override {
    ++rollbacks;
    rolledBackTo = previousSlot;
    boot = previousSlot;
  }
  void restart() override { ++restarts; }

  bool httpOpen(const char* host, uint16_t port, const char* path, const char* authorization, uint32_t from,
                EdgeOtaHttpAnswer& a) override {
    (void)host;
    (void)port;
    opens.push_back(from);
    openPaths.push_back(path);
    openAuth.push_back(authorization);
    if (noAnswer) return false;
    open = true;
    if (answerStatus) {
      a.status = answerStatus;
      a.contentLength = 0;
      return true;
    }
    if (from > 0 && !ignoreRange) {
      a.status = 206;
      a.rangeStart = from;
      a.contentLength = (int64_t)image.size() - from;
      pos = from;
    } else {
      a.status = 200;
      a.contentLength = (int64_t)image.size();
      pos = 0;
    }
    a.sha256 = shaHeader;
    return true;
  }
  int httpRead(uint8_t* buf, size_t max) override {
    if (!open) return -1;
    if (dropAt >= 0 && (int64_t)pos >= dropAt) {
      dropAt = -1;
      open = false;
      return -1;
    }
    if (stallAt >= 0 && (int64_t)pos >= stallAt) return 0;
    size_t n = image.size() - pos;
    if (n == 0) {
      open = false;
      return -1;
    }
    if (n > max) n = max;
    if (n > chunk) n = chunk;
    if (dropAt >= 0 && (int64_t)(pos + n) > dropAt) n = (size_t)(dropAt - (int64_t)pos);
    if (stallAt >= 0 && (int64_t)(pos + n) > stallAt) n = (size_t)(stallAt - (int64_t)pos);
    memcpy(buf, image.data() + pos, n);
    pos += n;
    return (int)n;
  }
  void httpClose() override { open = false; }
};

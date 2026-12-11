// A file-backed EdgeOtaPlatform for the desktop client (build/host_client --ota DIR), run against the conformance
// server's -ota checks. The directory plays the board: kv_<key> files are NVS, slot_<name>.bin the app slots, "boot"
// the boot partition. restart() and rollback() only set restartRequested; host_client then "boots" again.
// The download is plain HTTP (the conformance server has no TLS by default).
#pragma once

#include <string>

#include "edge/EdgeOta.h"

class HostOtaPlatform : public EdgeOtaPlatform {
 public:
  explicit HostOtaPlatform(const std::string& dir);
  ~HostOtaPlatform() override;
  bool restartRequested = false;

  const char* target() override { return "esp32"; }
  uint32_t slotBytes() override { return 1310720; }
  uint32_t freeHeap() override { return 1u << 20; }
  bool load(const char* key, std::string& value) override;
  bool save(const char* key, const std::string& value) override;
  bool erase(const char* key) override;
  bool beginImage(uint32_t size) override;
  bool writeImage(const uint8_t* data, size_t len) override;
  bool endImage() override;
  void abortImage() override;
  bool activateImage() override;
  std::string runningSlot() override { return _running; }
  std::string updateSlot() override { return _running == "app0" ? "app1" : "app0"; }
  void rollback(const std::string& previousSlot) override;
  void restart() override { restartRequested = true; }
  bool httpOpen(const char* host, uint16_t port, const char* path, const char* authorization, uint32_t from,
                EdgeOtaHttpAnswer& answer) override;
  int httpRead(uint8_t* buf, size_t max) override;
  void httpClose() override;

 private:
  std::string file(const std::string& name) const { return _dir + "/" + name; }
  bool writeFile(const std::string& name, const std::string& value);
  std::string _dir, _running;
  void* _image = nullptr;  // FILE*
  long long _sock = -1;
  std::string _pending;    // body bytes read with the headers
};

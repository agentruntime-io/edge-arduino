// AgentRuntime Edge device library - ESP32 part of over-the-air updates (Phase 5 part C).
// SPDX-License-Identifier: MIT
//
// Writes the image into the next OTA app partition (esp_ota_begin/write/end), switches the boot partition, keeps
// the update record and the security version in NVS (namespace "ar_ota"), and downloads over a second TLS client
// (WiFiClientSecure, the same pinned roots as the WebSocket) from the router.
//
// Rollback: Arduino-ESP32 3.x and 4.0 ship a bootloader with app rollback on (CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE)
// and validate a new image right at startup unless the sketch defines verifyRollbackLater() returning true. This file
// defines verifyRollbackLater(): it returns true only on the first boot after this library installed an image (a
// marker in RTC memory set just before the restart), so the image stays "pending verify" until the first welcome
// (esp_ota_mark_app_valid_cancel_rollback()); a reset before that makes the bootloader boot the old image. Images
// from other update paths are validated at startup as before. A sketch that defines its own verifyRollbackLater()
// builds with -DEDGE_OTA_NO_ROLLBACK_HOOK and calls edgeOtaDeferValidation() from it. See PORTING.md.
#pragma once

#if defined(ARDUINO_ARCH_ESP32)

#include <Arduino.h>

#include <string>

#include "EdgeOta.h"

class EdgeEsp32OtaPlatform : public EdgeOtaPlatform {
 public:
  EdgeEsp32OtaPlatform();
  ~EdgeEsp32OtaPlatform() override;
  // The download uses the same TLS settings as the WebSocket (AgentRuntimeEdge::enableOta copies them).
  void useTls(bool on) { _tls = on; }
  void setCACert(const char* pem) { _ca = pem; }

  const char* target() override;
  uint32_t slotBytes() override;
  uint32_t freeHeap() override;
  bool load(const char* key, std::string& value) override;
  bool save(const char* key, const std::string& value) override;
  bool erase(const char* key) override;
  bool beginImage(uint32_t size) override;
  bool writeImage(const uint8_t* data, size_t len) override;
  bool endImage() override;
  void abortImage() override;
  bool activateImage() override;
  std::string runningSlot() override;
  std::string updateSlot() override;
  bool pendingVerify() override;
  void markValid() override;
  void rollback(const std::string& previousSlot) override;
  void restart() override;
  bool httpOpen(const char* host, uint16_t port, const char* path, const char* authorization, uint32_t from,
                EdgeOtaHttpAnswer& answer) override;
  int httpRead(uint8_t* buf, size_t max) override;
  void httpClose() override;

 private:
  bool _tls = true;
  const char* _ca = nullptr;
  uint32_t _handle = 0;  // esp_ota_handle_t
  bool _writing = false;
  struct Download;  // HTTPClient and its TLS client, created per request (EdgeEsp32Ota.cpp)
  Download* _dl = nullptr;
  int64_t _left = -1;  // body bytes still expected
};

// True on the first boot after the library installed an image (see above); clears the marker.
bool edgeOtaDeferValidation();

#endif  // ARDUINO_ARCH_ESP32

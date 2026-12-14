// AgentRuntime Edge device library - ESP32 part of over-the-air updates (Phase 5 part C).
// SPDX-License-Identifier: MIT
#include "EdgeConfig.h"
// Full (JSON) build only: compiled when ArduinoJson is on the include path (EdgeConfig.h).
#if EDGE_WITH_JSON
#if defined(ARDUINO_ARCH_ESP32)

#include "EdgeEsp32Ota.h"

#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include <esp_attr.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <sdkconfig.h>

#include "EdgeRootCA.h"

static const char* const kNvsNamespace = "ar_ota";

// Set just before the restart into a new image, read once at the next boot (survives a software reset, not a power
// cut: after a power cut the bootloader rolls the unconfirmed image back anyway).
static const uint32_t kMarkerMagic = 0x4f544131u;  // "OTA1"
RTC_NOINIT_ATTR static uint32_t s_marker[2];

bool edgeOtaDeferValidation() {
  bool set = s_marker[0] == kMarkerMagic && s_marker[1] == ~kMarkerMagic;
  s_marker[0] = s_marker[1] = 0;
  return set;
}

#if !defined(EDGE_OTA_NO_ROLLBACK_HOOK)
// Arduino-ESP32 calls this before setup() when the bootloader has app rollback on; true keeps a new image pending
// until the library confirms it after the first welcome.
extern "C" bool verifyRollbackLater() { return edgeOtaDeferValidation(); }
#endif

struct EdgeEsp32OtaPlatform::Download {
  HTTPClient http;
  WiFiClientSecure secure;
  WiFiClient plain;
};

EdgeEsp32OtaPlatform::EdgeEsp32OtaPlatform() {}

EdgeEsp32OtaPlatform::~EdgeEsp32OtaPlatform() {
  httpClose();
  abortImage();
}

const char* EdgeEsp32OtaPlatform::target() { return CONFIG_IDF_TARGET; }

uint32_t EdgeEsp32OtaPlatform::slotBytes() {
  const esp_partition_t* p = esp_ota_get_next_update_partition(nullptr);
  return p ? p->size : 0;
}

uint32_t EdgeEsp32OtaPlatform::freeHeap() { return ESP.getFreeHeap(); }

bool EdgeEsp32OtaPlatform::load(const char* key, std::string& value) {
  Preferences p;
  if (!p.begin(kNvsNamespace, true)) return false;
  bool ok = false;
  if (p.isKey(key)) {
    String v = p.getString(key, "");
    value = v.c_str();
    ok = v.length() > 0;
  }
  p.end();
  return ok;
}

bool EdgeEsp32OtaPlatform::save(const char* key, const std::string& value) {
  Preferences p;
  if (!p.begin(kNvsNamespace, false)) return false;
  size_t n = p.putString(key, value.c_str());  // nvs_set_str + nvs_commit
  p.end();
  return n == value.size();
}

bool EdgeEsp32OtaPlatform::erase(const char* key) {
  Preferences p;
  if (!p.begin(kNvsNamespace, false)) return false;
  if (p.isKey(key)) p.remove(key);
  bool gone = !p.isKey(key);
  p.end();
  return gone;
}

bool EdgeEsp32OtaPlatform::beginImage(uint32_t size) {
  abortImage();
  const esp_partition_t* p = esp_ota_get_next_update_partition(nullptr);
  if (!p || size > p->size) return false;
  esp_ota_handle_t h = 0;
  if (esp_ota_begin(p, size, &h) != ESP_OK) return false;  // erases the sectors the image needs
  _handle = h;
  _writing = true;
  return true;
}

bool EdgeEsp32OtaPlatform::writeImage(const uint8_t* data, size_t len) {
  return _writing && esp_ota_write(_handle, data, len) == ESP_OK;
}

bool EdgeEsp32OtaPlatform::endImage() {
  if (!_writing) return false;
  _writing = false;
  return esp_ota_end(_handle) == ESP_OK;  // checks the app image (header, chip, checksum; signature with secure boot)
}

void EdgeEsp32OtaPlatform::abortImage() {
  if (!_writing) return;
  _writing = false;
  esp_ota_abort(_handle);
}

bool EdgeEsp32OtaPlatform::activateImage() {
  const esp_partition_t* p = esp_ota_get_next_update_partition(nullptr);
  return p && esp_ota_set_boot_partition(p) == ESP_OK;
}

std::string EdgeEsp32OtaPlatform::runningSlot() {
  const esp_partition_t* p = esp_ota_get_running_partition();
  return p ? p->label : "";
}

std::string EdgeEsp32OtaPlatform::updateSlot() {
  const esp_partition_t* p = esp_ota_get_next_update_partition(nullptr);
  return p ? p->label : "";
}

bool EdgeEsp32OtaPlatform::pendingVerify() {
  esp_ota_img_states_t st;
  const esp_partition_t* p = esp_ota_get_running_partition();
  return p && esp_ota_get_state_partition(p, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY;
}

void EdgeEsp32OtaPlatform::markValid() { esp_ota_mark_app_valid_cancel_rollback(); }

void EdgeEsp32OtaPlatform::rollback(const std::string& previousSlot) {
  if (pendingVerify()) esp_ota_mark_app_invalid_rollback_and_reboot();  // boots the last valid app; returns on error
  const esp_partition_t* p =
      esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, previousSlot.c_str());
  if (p) esp_ota_set_boot_partition(p);
  esp_restart();
}

void EdgeEsp32OtaPlatform::restart() {
  s_marker[0] = kMarkerMagic;
  s_marker[1] = ~kMarkerMagic;
  esp_restart();
}

bool EdgeEsp32OtaPlatform::httpOpen(const char* host, uint16_t port, const char* path, const char* authorization,
                                    uint32_t from, EdgeOtaHttpAnswer& answer) {
  httpClose();
  _dl = new Download();
  HTTPClient* http = &_dl->http;
  http->setTimeout(15000);
  http->setConnectTimeout(15000);
  http->setReuse(false);
  bool begun;
  if (_tls) {
    _dl->secure.setCACert(_ca ? _ca : EDGE_ROOT_CA_PEM);
    begun = http->begin(_dl->secure, host, port, path, true);
  } else {
    begun = http->begin(_dl->plain, host, port, path, false);
  }
  if (!begun) {
    httpClose();
    return false;
  }
  http->addHeader("Authorization", authorization);
  if (from > 0) http->addHeader("Range", String("bytes=") + String((unsigned long)from) + "-");
  const char* keys[] = {"Content-Range", "X-Firmware-SHA256"};
  http->collectHeaders(keys, 2);
  int code = http->GET();
  if (code <= 0) {  // HTTPC_ERROR_*: no answer
    httpClose();
    return false;
  }
  answer.status = code;
  answer.contentLength = http->getSize();  // -1 when not given
  String range = http->header("Content-Range");  // "bytes <first>-<last>/<total>"
  if (range.startsWith("bytes ")) answer.rangeStart = atoll(range.c_str() + 6);
  String sha = http->header("X-Firmware-SHA256");
  sha.toLowerCase();
  answer.sha256 = sha.c_str();
  _left = answer.contentLength;
  return true;
}

int EdgeEsp32OtaPlatform::httpRead(uint8_t* buf, size_t max) {
  if (!_dl) return -1;
  auto* s = _dl->http.getStreamPtr();
  if (!s || _left == 0) return -1;
  int avail = s->available();
  if (avail > 0) {
    size_t want = max;
    if ((size_t)avail < want) want = (size_t)avail;
    if (_left > 0 && (int64_t)want > _left) want = (size_t)_left;
    int n = s->read(buf, want);
    if (n > 0 && _left > 0) _left -= n;
    return n < 0 ? -1 : n;
  }
  return s->connected() ? 0 : -1;
}

void EdgeEsp32OtaPlatform::httpClose() {
  if (_dl) {
    _dl->http.end();
    delete _dl;
    _dl = nullptr;
  }
  _left = -1;
}

#endif  // ARDUINO_ARCH_ESP32

#endif  // EDGE_WITH_JSON

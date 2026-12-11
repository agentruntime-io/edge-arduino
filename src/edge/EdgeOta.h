// AgentRuntime Edge device library - signed over-the-air firmware updates (Phase 5 part C).
// SPDX-License-Identifier: MIT
//
// Opt-in: edge.enableOta("pump-ctl", SIGNING_PUBLIC_KEY_PEM, SECURITY_VERSION). The client then announces "ota" in
// hello (product, target, trusted key ids, security version, slot size) and takes update offers:
//
//   cloud -> device  {"v":1,"type":"ota","id":"rt_…","url":"/v1/edge/firmware/rt_…","manifest":"…","sig":"…","ttl_ms":600000}
//   cloud -> device  {"v":1,"type":"ota_cancel","id":"rt_…"}
//   device -> cloud  {"v":1,"type":"ota_status","id":"rt_…","status":"accepted"|"deferred"|"downloading"|…}
//
// An offer is checked before anything is downloaded (EdgeOtaManifest.h: trusted key, signature, manifest, product,
// target, security_version, size), then the image streams from the router (GET <url>, the endpoint key, Range resume)
// into the other app slot with SHA-256 computed on the way; only a matching hash sets the boot slot. After the reboot
// the new image must reach a welcome within 3 boots and 10 minutes, else the library boots the old image again. The
// hello after the reboot carries {"ota":{"id","result":"booted"|"rolled_back"}}.
//
// The board-specific part (flash slots, boot partition, persistent store, HTTPS download, restart) is EdgeOtaPlatform;
// ESP32 ships with EdgeEsp32OtaPlatform (EdgeEsp32Ota.h). The flow itself is board-independent and host-tested.
#pragma once

#include <ArduinoJson.h>
#include <stdint.h>

#include <functional>
#include <string>
#include <vector>

#include "EdgeClient.h"
#include "EdgeOtaManifest.h"

namespace EdgeOtaConst {
static const uint32_t kMinFreeHeap = 60 * 1024;       // below this at the start of a download: low_memory
static const uint32_t kDefaultDeferSeconds = 900;     // retry_after_s of a deferral (D17)
static const int kMaxBootTries = 3;                   // boots of a new image without a welcome (D19)
static const uint32_t kConfirmWindowMs = 600000;      // 10 minutes from boot to the first welcome (D19)
static const uint8_t kMaxDownloadRetries = 5;         // reopen attempts after a dropped download
static const uint32_t kRestartDelayMs = 1500;         // after "rebooting", so the frame leaves first
static const size_t kChunkBytes = 2048;               // read and flash-write unit
static const size_t kBytesPerLoop = 16 * 1024;        // most bytes handled in one loop() call
}  // namespace EdgeOtaConst

// What the sketch sees before an update starts (onOta). Only offers that passed every check reach it.
struct EdgeOtaOffer {
  std::string id;        // rollout target id (rt_…)
  std::string version;   // the new firmware version
  int64_t securityVersion = 0;
  uint32_t size = 0;     // image bytes
};

// The answer to the download request.
struct EdgeOtaHttpAnswer {
  int status = 0;              // HTTP status
  int64_t contentLength = -1;  // Content-Length, -1 when absent
  int64_t rangeStart = -1;     // first byte of a 206 (Content-Range), -1 when absent
  std::string sha256;          // X-Firmware-SHA256, "" when absent
};

// The board-specific part of an update. Every method is called from EdgeClient::loop().
class EdgeOtaPlatform {
 public:
  virtual ~EdgeOtaPlatform() {}
  // The chip family the image must be built for, as the manifest's "target" (for example "esp32", "esp32s3").
  virtual const char* target() = 0;
  // Bytes of the slot the next image goes to; 0 when the partition table has none (OTA then is not announced).
  virtual uint32_t slotBytes() = 0;
  virtual uint32_t freeHeap() = 0;

  // A small persistent store (NVS on ESP32). save() returns true only once the value is committed.
  virtual bool load(const char* key, std::string& value) = 0;
  virtual bool save(const char* key, const std::string& value) = 0;
  virtual bool erase(const char* key) = 0;

  // Writing the image into the update slot.
  virtual bool beginImage(uint32_t size) = 0;
  virtual bool writeImage(const uint8_t* data, size_t len) = 0;
  virtual bool endImage() = 0;  // false: the image is not a valid app for this chip
  virtual void abortImage() = 0;
  // Boot the written image at the next restart.
  virtual bool activateImage() = 0;
  // Names of the running slot and of the slot beginImage() writes to.
  virtual std::string runningSlot() = 0;
  virtual std::string updateSlot() = 0;
  // Bootloader app rollback: true while the running image waits for confirmation; markValid() confirms it.
  virtual bool pendingVerify() { return false; }
  virtual void markValid() {}
  // Boot `previousSlot` again and restart (does not return on a board).
  virtual void rollback(const std::string& previousSlot) = 0;
  // Restart into the activated image (does not return on a board).
  virtual void restart() = 0;

  // GET https://host:port/path with "Authorization: <authorization>" and, when from > 0, "Range: bytes=<from>-".
  // True when an answer's headers arrived (fill `answer`); false when no answer came. The body is then read with
  // httpRead(): > 0 bytes, 0 when nothing arrived yet, < 0 when the connection closed.
  virtual bool httpOpen(const char* host, uint16_t port, const char* path, const char* authorization, uint32_t from,
                        EdgeOtaHttpAnswer& answer) = 0;
  virtual int httpRead(uint8_t* buf, size_t max) = 0;
  virtual void httpClose() = 0;
};

class EdgeOta : public EdgeClientExtension {
 public:
  EdgeOta(EdgeClient& client, EdgeOtaPlatform& platform);
  ~EdgeOta() override;

  // product: the name compiled into this firmware (an image for another product is refused); publicKeyPem: the
  // workspace's signing public key (PEM, ECDSA P-256); securityVersion: this image's anti-downgrade number.
  // False (OTA stays off) when the key or the product is not valid. Also reads what an earlier update left.
  bool configure(const char* product, const char* publicKeyPem, uint32_t securityVersion);
  // A second trusted key, for a signing key changeover (at most two).
  bool addKey(const char* publicKeyPem);
  void onOffer(std::function<bool(const EdgeOtaOffer&)> cb) { _onOffer = cb; }
  void setDeferSeconds(uint32_t s) { _deferSeconds = s; }

  // EdgeClientExtension
  void hello(JsonObject hello, JsonObject device, JsonArray features) override;
  bool frame(const char* type, JsonDocument& frame) override;
  void welcome(bool first) override;
  void loop() override;

  // Introspection (tests, diagnostics).
  bool enabled() const { return _keyCount > 0; }
  const char* phase() const;
  int64_t securityVersion() const { return _securityVersion; }
  const std::string& keyId(size_t i) const { return _keys[i].id; }
  uint32_t received() const { return _received; }
  bool confirming() const { return _trial; }

 private:
  enum class Job { None, Downloading, Retry, Rebooting };
  struct Offer {
    std::string id, url, manifest, sig;
    uint32_t ttlMs = 0, at = 0;
  };
  struct Record {
    std::string id, version, prev, slot, result;
    int64_t securityVersion = 0;
    int boots = 0;
  };

  void startOffer(const Offer& o);
  bool openDownload();
  void pump();
  void retryOrFail();
  void finish();
  void fail(const char* code);
  void endJob();
  void status(const char* st, int pct = -1, const char* error = nullptr);
  void sendFrame(JsonDocument& d, bool remember);
  void bootCheck();
  bool loadRecord(Record& r);
  bool saveRecord(const Record& r);
  void storeSecurityVersion(int64_t sv);
  uint32_t now();

  EdgeClient& _c;
  EdgeOtaPlatform& _p;
  std::string _product;
  EdgeOtaKey _keys[2];
  size_t _keyCount = 0;
  int64_t _securityVersion = 0;  // max(compiled, stored): what hello reports and offers are checked against
  std::function<bool(const EdgeOtaOffer&)> _onOffer;
  uint32_t _deferSeconds = EdgeOtaConst::kDefaultDeferSeconds;

  bool _haveOffer = false;
  Offer _offer;

  Job _job = Job::None;
  std::string _id, _path;
  EdgeOtaManifest _m;
  uint32_t _received = 0;
  int _decile = -1;
  uint8_t _retries = 0;
  uint32_t _retryAt = 0, _restartAt = 0;
  bool _imageOpen = false, _httpOpen = false;
  EdgeOtaSha256 _sha;
  std::vector<uint8_t> _buf;
  std::string _lastStatus;  // the last ota_status frame of the current job (sent again on a repeated offer)
  std::string _unsent;      // a status frame that could not be sent (sent after the next welcome)

  // After a reboot into a new image (or back to the old one): the result for hello, and the confirmation window.
  Record _rec;
  bool _haveRec = false;
  bool _trial = false;
  uint32_t _bootAt = 0;
};

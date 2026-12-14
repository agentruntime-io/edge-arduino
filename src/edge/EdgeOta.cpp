// AgentRuntime Edge device library - signed over-the-air firmware updates (Phase 5 part C).
// SPDX-License-Identifier: MIT
#include "EdgeConfig.h"
// Full (JSON) build only: compiled when ArduinoJson is on the include path (EdgeConfig.h).
#if EDGE_WITH_JSON
#include "EdgeOta.h"

#if EDGE_OTA_SUPPORTED

#include <stdlib.h>
#include <string.h>

using namespace EdgeOtaConst;
using namespace EdgeOtaCodes;

static const char* const kUrlPrefix = "/v1/edge/firmware/";
static const char* const kRecordKey = "pending";  // the update that rebooted the board, until its result is reported
static const char* const kSecurityKey = "sv";      // the highest confirmed security_version

// ---------------------------------------------------------------------------------------------------------------
// EdgeClient entry points (defined here so a sketch without OTA links none of it).

bool EdgeClient::enableOta(const char* product, const char* publicKeyPem, uint32_t securityVersion,
                           EdgeOtaPlatform& platform) {
  if (_ota) return false;  // once
  EdgeOta* o = new EdgeOta(*this, platform);
  if (!o->configure(product, publicKeyPem, securityVersion)) {
    delete o;
    log("ota: not enabled (invalid product or public key, or no update slot)");
    return false;
  }
  delete _ext;
  _ext = o;
  _ota = o;
  return true;
}

bool EdgeClient::addOtaKey(const char* publicKeyPem) { return _ota && _ota->addKey(publicKeyPem); }

void EdgeClient::onOta(std::function<bool(const EdgeOtaOffer&)> cb, uint32_t retryAfterS) {
  if (!_ota) return;
  _ota->onOffer(cb);
  _ota->setDeferSeconds(retryAfterS);
}

// ---------------------------------------------------------------------------------------------------------------

EdgeOta::EdgeOta(EdgeClient& client, EdgeOtaPlatform& platform) : _c(client), _p(platform) {}

EdgeOta::~EdgeOta() {
  if (_httpOpen) _p.httpClose();
  if (_imageOpen) _p.abortImage();
}

uint32_t EdgeOta::now() { return _c._t.millis(); }

static bool validProductName(const char* s) {
  EdgeOtaManifest m;
  m.v = 1;
  m.product = s ? s : "";
  m.target = "t";
  m.version = "1";
  m.securityVersion = 0;
  m.size = 1;
  m.sha256 = std::string(64, '0');
  m.keyId = "k_0000000000000000";
  m.createdAt = "2026-01-01T00:00:00Z";
  return edgeOtaValidate(m) == nullptr;
}

bool EdgeOta::configure(const char* product, const char* publicKeyPem, uint32_t securityVersion) {
  if (!validProductName(product) || securityVersion > (uint32_t)EdgeOtaLimits::kMaxSecurityVersion) return false;
  if (!edgeOtaParsePublicKey(publicKeyPem, _keys[0])) return false;
  if (_p.slotBytes() == 0 || !_p.target() || !*_p.target()) return false;
  _keyCount = 1;
  _product = product;
  _securityVersion = securityVersion;
  std::string stored;
  if (_p.load(kSecurityKey, stored)) {
    long long sv = atoll(stored.c_str());
    if (sv > _securityVersion && sv <= EdgeOtaLimits::kMaxSecurityVersion) _securityVersion = sv;
  }
  _bootAt = now();
  bootCheck();
  return true;
}

bool EdgeOta::addKey(const char* publicKeyPem) {
  if (_keyCount == 0 || _keyCount >= 2) return false;
  EdgeOtaKey k;
  if (!edgeOtaParsePublicKey(publicKeyPem, k) || k.id == _keys[0].id) return false;
  _keys[_keyCount++] = k;
  return true;
}

const char* EdgeOta::phase() const {
  switch (_job) {
    case Job::Downloading: return "downloading";
    case Job::Retry: return "retry";
    case Job::Rebooting: return "rebooting";
    case Job::None: break;
  }
  return _trial ? "confirming" : "idle";
}

// ---------------------------------------------------------------------------------------------------------------
// The record of an installed update: written before the boot slot is switched, read at every boot until the result
// has been reported.

bool EdgeOta::loadRecord(Record& r) {
  std::string s;
  if (!_p.load(kRecordKey, s)) return false;
  JsonDocument d;
  if (deserializeJson(d, s) || !d["id"].is<const char*>()) return false;
  r.id = d["id"].as<const char*>();
  r.version = d["version"] | "";
  r.prev = d["prev"] | "";
  r.slot = d["slot"] | "";
  r.result = d["result"] | "";
  r.securityVersion = d["sv"] | (int64_t)0;
  r.boots = d["boots"] | 0;
  return true;
}

bool EdgeOta::saveRecord(const Record& r) {
  JsonDocument d;
  d["id"] = r.id;
  d["version"] = r.version;
  d["prev"] = r.prev;
  d["slot"] = r.slot;
  d["sv"] = r.securityVersion;
  d["boots"] = r.boots;
  if (!r.result.empty()) d["result"] = r.result;
  std::string s;
  serializeJson(d, s);
  return _p.save(kRecordKey, s);
}

void EdgeOta::storeSecurityVersion(int64_t sv) {
  std::string stored;
  long long cur = _p.load(kSecurityKey, stored) ? atoll(stored.c_str()) : -1;
  if (sv > cur) _p.save(kSecurityKey, std::to_string((long long)sv));
  if (sv > _securityVersion) _securityVersion = sv;
}

// At boot: did an update reboot this board, and is this the new image or the old one again?
void EdgeOta::bootCheck() {
  _haveRec = loadRecord(_rec);
  if (!_haveRec) return;
  if (!_rec.result.empty()) return;  // decided on an earlier boot; reported after the next welcome
  if (_p.runningSlot() == _rec.slot) {
    _rec.boots++;
    if (_rec.boots > kMaxBootTries) {
      _c.log("ota: new image did not reach a welcome in %d boots; booting the previous image", kMaxBootTries);
      _rec.result = "rolled_back";
      saveRecord(_rec);
      _p.rollback(_rec.prev);
      return;
    }
    saveRecord(_rec);
    _trial = true;
    _c.log("ota: new image %s, boot %d; confirming after the first welcome", _rec.version.c_str(), _rec.boots);
  } else {
    // The bootloader (app rollback) or this library went back to the old image.
    _rec.result = "rolled_back";
    saveRecord(_rec);
    _c.log("ota: update %s was rolled back", _rec.id.c_str());
  }
}

// ---------------------------------------------------------------------------------------------------------------
// Hooks

void EdgeOta::hello(JsonObject hello, JsonObject device, JsonArray features) {
  if (_keyCount == 0) return;
  features.add("ota");
  JsonObject o = device["ota"].to<JsonObject>();
  o["target"] = _p.target();
  o["product"] = _product;
  JsonArray ids = o["key_ids"].to<JsonArray>();
  for (size_t i = 0; i < _keyCount; ++i) ids.add(_keys[i].id);
  o["security_version"] = _securityVersion;
  o["slot_bytes"] = _p.slotBytes();
  if (_haveRec) {
    JsonObject r = hello["ota"].to<JsonObject>();
    r["id"] = _rec.id;
    r["result"] = _rec.result.empty() ? "booted" : _rec.result.c_str();
  }
}

bool EdgeOta::frame(const char* type, JsonDocument& d) {
  if (_keyCount == 0) return false;
  if (!strcmp(type, "ota")) {
    Offer o;
    o.id = d["id"] | "";
    o.url = d["url"] | "";
    o.manifest = d["manifest"] | "";
    o.sig = d["sig"] | "";
    o.ttlMs = d["ttl_ms"] | (uint32_t)0;
    o.at = now();
    if (o.id.empty() || o.id.size() > 64) {
      _c.log("ota: offer without an id; ignored");
      return true;
    }
    _offer = o;  // handled from loop(); the latest offer wins
    _haveOffer = true;
    return true;
  }
  if (!strcmp(type, "ota_cancel")) {
    const char* id = d["id"] | "";
    if (_haveOffer && _offer.id == id) _haveOffer = false;
    if ((_job == Job::Downloading || _job == Job::Retry) && _id == id) {
      _c.log("ota: update %s cancelled", id);
      fail(Cancelled);
    }
    return true;
  }
  return false;
}

void EdgeOta::welcome(bool first) {
  (void)first;
  if (_haveRec) {
    if (_trial) {
      // The new image reached the platform: keep it.
      if (_p.pendingVerify()) _p.markValid();
      storeSecurityVersion(_rec.securityVersion);
      if (_c._fw != _rec.version)
        _c.log("ota: firmware version %s differs from the manifest's %s; the platform counts it as rolled back",
               _c._fw.c_str(), _rec.version.c_str());
      JsonDocument s;
      s["v"] = EdgeProtocol::kProtocolVersion;
      s["type"] = "ota_status";
      s["id"] = _rec.id;
      s["status"] = "confirmed";
      sendFrame(s, false);
      _c.log("ota: update %s confirmed (%s)", _rec.id.c_str(), _rec.version.c_str());
    } else {
      JsonDocument s;
      s["v"] = EdgeProtocol::kProtocolVersion;
      s["type"] = "ota_status";
      s["id"] = _rec.id;
      s["status"] = "rolled_back";
      sendFrame(s, false);
    }
    _p.erase(kRecordKey);
    _haveRec = false;
    _trial = false;
  }
  if (!_unsent.empty()) {
    std::string f = _unsent;
    _unsent.clear();
    if (!_c.sendRaw(f)) _unsent = f;
  }
}

void EdgeOta::loop() {
  if (_keyCount == 0) return;
  uint32_t t = now();
  if (_trial && t - _bootAt >= kConfirmWindowMs) {
    _trial = false;
    _c.log("ota: no welcome within 10 minutes of booting the new image; booting the previous image");
    _rec.result = "rolled_back";
    saveRecord(_rec);
    _p.rollback(_rec.prev);
    return;
  }
  switch (_job) {
    case Job::Rebooting:
      if (t - _restartAt < 0x80000000u) {
        _job = Job::None;
        _p.restart();
      }
      return;
    case Job::Retry:
      if ((int32_t)(t - _retryAt) >= 0) {
        _job = Job::Downloading;
        if (!openDownload()) return;
      } else {
        break;
      }
      [[fallthrough]];
    case Job::Downloading:
      pump();
      break;
    case Job::None:
      break;
  }
  if (_haveOffer && _c.ready()) {
    Offer o = _offer;
    _haveOffer = false;
    startOffer(o);
  }
}

// ---------------------------------------------------------------------------------------------------------------
// One update

void EdgeOta::sendFrame(JsonDocument& d, bool remember) {
  std::string f;
  serializeJson(d, f);
  if (remember) _lastStatus = f;
  if (_c.ready() && _c.sendRaw(f)) {
    _unsent.clear();
  } else {
    _unsent = f;  // the latest status goes out after the next welcome
  }
}

void EdgeOta::status(const char* st, int pct, const char* error) {
  JsonDocument d;
  d["v"] = EdgeProtocol::kProtocolVersion;
  d["type"] = "ota_status";
  d["id"] = _id;
  d["status"] = st;
  if (pct >= 0) d["pct"] = pct;
  if (error) d["error"] = error;
  sendFrame(d, true);
}

void EdgeOta::startOffer(const Offer& o) {
  if (_job != Job::None) {
    if (o.id == _id && !_lastStatus.empty()) {
      _c.sendRaw(_lastStatus);  // offered again after a reconnect: say where it stands
    } else if (o.id != _id) {
      _c.log("ota: offer %s while %s is running; ignored", o.id.c_str(), _id.c_str());
    }
    return;
  }
  if (_trial) {
    _c.log("ota: offer %s while the new image is not confirmed; ignored", o.id.c_str());
    return;
  }
  if (o.ttlMs && now() - o.at > o.ttlMs) {
    _c.log("ota: offer %s expired before it could start", o.id.c_str());
    return;
  }
  _id = o.id;
  _lastStatus.clear();
  EdgeOtaDeviceInfo dev;
  dev.product = _product;
  dev.target = _p.target();
  dev.keys = _keys;
  dev.keyCount = _keyCount;
  dev.securityVersion = _securityVersion;
  dev.slotBytes = _p.slotBytes();
  EdgeOtaManifest m;
  const char* err = edgeOtaCheckOffer(dev, o.manifest.data(), o.manifest.size(), o.sig.c_str(), m);
  if (!err && (o.url.compare(0, strlen(kUrlPrefix), kUrlPrefix) != 0 || o.url.size() > 128)) err = DownloadFailed;
  if (err) {
    _c.log("ota: offer %s refused: %s", o.id.c_str(), err);
    status("failed", -1, err);
    _id.clear();
    return;
  }
  EdgeOtaOffer info;
  info.id = o.id;
  info.version = m.version;
  info.securityVersion = m.securityVersion;
  info.size = (uint32_t)m.size;
  if (_onOffer && !_onOffer(info)) {
    JsonDocument d;
    d["v"] = EdgeProtocol::kProtocolVersion;
    d["type"] = "ota_status";
    d["id"] = _id;
    d["status"] = "deferred";
    d["retry_after_s"] = _deferSeconds;
    sendFrame(d, false);
    _c.log("ota: offer %s deferred by the sketch", o.id.c_str());
    _id.clear();
    return;
  }
  if (_p.freeHeap() < kMinFreeHeap) {
    status("failed", -1, LowMemory);
    _id.clear();
    return;
  }
  _m = m;
  _path = o.url;
  _received = 0;
  _decile = -1;
  _retries = 0;
  if (!_p.beginImage((uint32_t)m.size)) {
    status("failed", -1, WriteFailed);
    _id.clear();
    return;
  }
  _imageOpen = true;
  _buf.assign(kChunkBytes, 0);
  _sha.begin();
  _job = Job::Downloading;
  _c.log("ota: installing %s (%s, %lu bytes)", _id.c_str(), m.version.c_str(), (unsigned long)m.size);
  status("accepted");
  if (openDownload()) pump();
}

bool EdgeOta::openDownload() {
  EdgeOtaHttpAnswer a;
  bool answered = _p.httpOpen(_c._host.c_str(), _c._port, _path.c_str(), _c._auth.c_str(), _received, a);
  _httpOpen = answered;
  if (!answered || a.status == 429 || a.status >= 500) {
    _c.log("ota: download %s: %s", _id.c_str(), answered ? "server busy" : "no answer");
    retryOrFail();
    return false;
  }
  if (a.status == 200 && _received > 0) {
    // The server ignored Range: start the image again.
    _p.abortImage();
    _imageOpen = _p.beginImage((uint32_t)_m.size);
    if (!_imageOpen) {
      fail(WriteFailed);
      return false;
    }
    _received = 0;
    _sha.begin();
  } else if (a.status == 206) {
    if (a.rangeStart != (int64_t)_received) {
      _c.log("ota: download %s resumed at the wrong offset", _id.c_str());
      fail(DownloadFailed);
      return false;
    }
  } else if (a.status != 200) {
    _c.log("ota: download %s refused: HTTP %d", _id.c_str(), a.status);  // 403 no_live_offer: the offer is gone
    fail(DownloadFailed);
    return false;
  }
  if (a.contentLength >= 0 && a.contentLength != _m.size - (int64_t)_received) {
    fail(DownloadFailed);
    return false;
  }
  if (!a.sha256.empty() && a.sha256 != _m.sha256) {
    fail(HashMismatch);
    return false;
  }
  if (_decile < 0) {
    _decile = 0;
    status("downloading", 0);
  }
  return true;
}

void EdgeOta::retryOrFail() {
  if (_httpOpen) _p.httpClose();
  _httpOpen = false;
  if (++_retries > kMaxDownloadRetries) {
    fail(DownloadFailed);
    return;
  }
  uint32_t wait = 1000u << (_retries - 1);
  if (wait > 30000) wait = 30000;
  _retryAt = now() + wait;
  _job = Job::Retry;
  _c.log("ota: download %s interrupted at %lu bytes; resuming in %lu ms", _id.c_str(), (unsigned long)_received,
         (unsigned long)wait);
}

void EdgeOta::pump() {
  if (_job != Job::Downloading) return;
  size_t budget = kBytesPerLoop;
  uint32_t size = (uint32_t)_m.size;
  while (budget > 0 && _received < size) {
    size_t want = size - _received;
    if (want > _buf.size()) want = _buf.size();
    int n = _p.httpRead(_buf.data(), want);
    if (n == 0) return;
    if (n < 0) {
      retryOrFail();
      return;
    }
    if (!_p.writeImage(_buf.data(), (size_t)n)) {
      fail(WriteFailed);
      return;
    }
    _sha.update(_buf.data(), (size_t)n);
    _received += (uint32_t)n;
    budget = budget > (size_t)n ? budget - (size_t)n : 0;
    int decile = (int)((uint64_t)_received * 10 / size);
    if (decile > _decile) {
      _decile = decile;
      status("downloading", decile * 10);
    }
  }
  if (_received >= size) finish();
}

void EdgeOta::finish() {
  if (_httpOpen) _p.httpClose();
  _httpOpen = false;
  status("verifying");
  if (_sha.finishHex() != _m.sha256) {
    fail(HashMismatch);
    return;
  }
  _imageOpen = false;
  if (!_p.endImage()) {
    _p.abortImage();
    status("failed", -1, WriteFailed);
    endJob();
    return;
  }
  status("installing");
  Record r;
  r.id = _id;
  r.version = _m.version;
  r.securityVersion = _m.securityVersion;
  r.prev = _p.runningSlot();
  r.slot = _p.updateSlot();
  if (!saveRecord(r) || !_p.activateImage()) {
    _p.erase(kRecordKey);
    status("failed", -1, WriteFailed);
    endJob();
    return;
  }
  status("rebooting");
  _c.log("ota: %s installed; restarting", _m.version.c_str());
  _buf.clear();
  _buf.shrink_to_fit();
  _job = Job::Rebooting;
  _restartAt = now() + kRestartDelayMs;
}

void EdgeOta::fail(const char* code) {
  if (_httpOpen) _p.httpClose();
  _httpOpen = false;
  if (_imageOpen) _p.abortImage();
  _imageOpen = false;
  _c.log("ota: update %s failed: %s", _id.c_str(), code);
  status("failed", -1, code);
  endJob();
}

void EdgeOta::endJob() {
  _job = Job::None;
  _id.clear();
  _buf.clear();
  _buf.shrink_to_fit();
}

#else  // !EDGE_OTA_SUPPORTED: one sketch builds for every board; OTA stays off (not announced).

bool EdgeClient::enableOta(const char*, const char*, uint32_t, EdgeOtaPlatform&) { return false; }
bool EdgeClient::addOtaKey(const char*) { return false; }
void EdgeClient::onOta(std::function<bool(const EdgeOtaOffer&)>, uint32_t) {}

#endif  // EDGE_OTA_SUPPORTED

#endif  // EDGE_WITH_JSON

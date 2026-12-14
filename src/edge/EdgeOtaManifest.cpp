// AgentRuntime Edge device library - signed firmware manifests (over-the-air updates, Phase 5 part C).
// SPDX-License-Identifier: MIT
#include "EdgeConfig.h"
// Full (JSON) build only: compiled when ArduinoJson is on the include path (EdgeConfig.h).
#if EDGE_WITH_JSON
#include "EdgeOtaManifest.h"

#if EDGE_OTA_SUPPORTED

#include <ArduinoJson.h>
#include <string.h>

#include <mbedtls/build_info.h>
#include <mbedtls/md.h>
#include <mbedtls/pk.h>

// mbedTLS 4 (Arduino-ESP32 core 4.0, ESP-IDF 6) runs all crypto through PSA, which must be initialised first;
// calling psa_crypto_init() again is harmless. mbedTLS 3.6 (core 3.x, the host tests) needs no PSA here.
#if (defined(MBEDTLS_VERSION_NUMBER) && MBEDTLS_VERSION_NUMBER >= 0x04000000) || defined(TF_PSA_CRYPTO_VERSION_NUMBER)
#include <psa/crypto.h>
#define EDGE_OTA_PSA_INIT() (void)psa_crypto_init()
#else
#define EDGE_OTA_PSA_INIT() ((void)0)
#endif

using namespace EdgeOtaCodes;
using namespace EdgeOtaLimits;

namespace {

bool isLowerHex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }
bool isDigit(char c) { return c >= '0' && c <= '9'; }
bool isLowerAlnum(char c) { return (c >= 'a' && c <= 'z') || isDigit(c); }
bool isAlnum(char c) { return isLowerAlnum(c) || (c >= 'A' && c <= 'Z'); }

// ^[a-z0-9][a-z0-9._-]{0,63}$
bool validProduct(const std::string& s) {
  if (s.empty() || s.size() > 64 || !isLowerAlnum(s[0])) return false;
  for (char c : s)
    if (!isLowerAlnum(c) && c != '.' && c != '_' && c != '-') return false;
  return true;
}

// ^[a-z0-9][a-z0-9_-]{0,31}$
bool validTarget(const std::string& s) {
  if (s.empty() || s.size() > 32 || !isLowerAlnum(s[0])) return false;
  for (char c : s)
    if (!isLowerAlnum(c) && c != '_' && c != '-') return false;
  return true;
}

// ^[0-9A-Za-z][0-9A-Za-z.+_-]{0,63}$
bool validVersion(const std::string& s) {
  if (s.empty() || s.size() > 64 || !isAlnum(s[0])) return false;
  for (char c : s)
    if (!isAlnum(c) && c != '.' && c != '+' && c != '_' && c != '-') return false;
  return true;
}

bool validSha256(const std::string& s) {
  if (s.size() != 64) return false;
  for (char c : s)
    if (!isLowerHex(c)) return false;
  return true;
}

// ^k_[0-9a-f]{16}$
bool validKeyId(const std::string& s) {
  if (s.size() != 18 || s[0] != 'k' || s[1] != '_') return false;
  for (size_t i = 2; i < s.size(); ++i)
    if (!isLowerHex(s[i])) return false;
  return true;
}

int num(const std::string& s, size_t at, size_t n) {
  int v = 0;
  for (size_t i = 0; i < n; ++i) v = v * 10 + (s[at + i] - '0');
  return v;
}

// ^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$ and a real time (Go's time.Parse(time.RFC3339)).
bool validCreatedAt(const std::string& s) {
  static const char shape[] = "dddd-dd-ddTdd:dd:ddZ";
  if (s.size() != sizeof shape - 1) return false;
  for (size_t i = 0; i < s.size(); ++i) {
    if (shape[i] == 'd' ? !isDigit(s[i]) : s[i] != shape[i]) return false;
  }
  int year = num(s, 0, 4), month = num(s, 5, 2), day = num(s, 8, 2);
  int hour = num(s, 11, 2), minute = num(s, 14, 2), second = num(s, 17, 2);
  if (month < 1 || month > 12 || hour > 23 || minute > 59 || second > 59 || day < 1) return false;
  static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  int dim = days[month - 1];
  bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
  if (month == 2 && leap) dim = 29;
  return day <= dim;
}

const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int b64Value(char c) {
  const char* p = c ? strchr(kB64, c) : nullptr;
  return p ? (int)(p - kB64) : -1;
}

// The DER SubjectPublicKeyInfo of an uncompressed P-256 key is this 26-byte prefix and the 65-byte point (04 X Y).
const unsigned char kP256SpkiPrefix[] = {0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01,
                                         0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07, 0x03, 0x42, 0x00};
const size_t kP256SpkiBytes = sizeof kP256SpkiPrefix + 65;

bool sha256(const unsigned char* data, size_t len, unsigned char out[32]) {
  EDGE_OTA_PSA_INIT();
  const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  return info && mbedtls_md(info, data, len, out) == 0;
}

std::string hex(const unsigned char* d, size_t n) {
  static const char digits[] = "0123456789abcdef";
  std::string s;
  s.reserve(n * 2);
  for (size_t i = 0; i < n; ++i) {
    s += digits[d[i] >> 4];
    s += digits[d[i] & 15];
  }
  return s;
}

bool trusted(const EdgeOtaDeviceInfo& dev, const std::string& keyId, const EdgeOtaKey** key) {
  for (size_t i = 0; i < dev.keyCount; ++i) {
    if (dev.keys[i].id == keyId) {
      *key = &dev.keys[i];
      return true;
    }
  }
  return false;
}

}  // namespace

std::string edgeOtaCanonical(const EdgeOtaManifest& m) {
  std::string b;
  b.reserve(320);
  b += "{\"created_at\":\"";
  b += m.createdAt;
  b += "\",\"key_id\":\"";
  b += m.keyId;
  b += "\",\"product\":\"";
  b += m.product;
  b += "\",\"security_version\":";
  b += std::to_string((long long)m.securityVersion);
  b += ",\"sha256\":\"";
  b += m.sha256;
  b += "\",\"size\":";
  b += std::to_string((long long)m.size);
  b += ",\"target\":\"";
  b += m.target;
  b += "\",\"v\":";
  b += std::to_string(m.v);
  b += ",\"version\":\"";
  b += m.version;
  b += "\"}";
  return b;
}

const char* edgeOtaValidate(const EdgeOtaManifest& m) {
  if (m.v != 1 || !validProduct(m.product) || !validTarget(m.target) || !validVersion(m.version) ||
      m.securityVersion < 0 || m.securityVersion > kMaxSecurityVersion || m.size < 1 || m.size > kMaxImageBytes ||
      !validSha256(m.sha256) || !validKeyId(m.keyId) || !validCreatedAt(m.createdAt))
    return InvalidManifest;
  return nullptr;
}

const char* edgeOtaParseManifest(const char* raw, size_t len, EdgeOtaManifest& out) {
  out = EdgeOtaManifest();
  if (!raw || len == 0 || len > kMaxManifestBytes) return InvalidManifest;
  JsonDocument d;
  if (deserializeJson(d, raw, len, DeserializationOption::NestingLimit(2)) || !d.is<JsonObjectConst>())
    return InvalidManifest;
  // Like Go's decoder with DisallowUnknownFields: only the nine keys, each of its JSON type; integers only.
  for (JsonPairConst kv : d.as<JsonObjectConst>()) {
    const char* k = kv.key().c_str();
    JsonVariantConst v = kv.value();
    std::string* str = nullptr;
    int64_t* integer = nullptr;
    if (!strcmp(k, "product")) str = &out.product;
    else if (!strcmp(k, "target")) str = &out.target;
    else if (!strcmp(k, "version")) str = &out.version;
    else if (!strcmp(k, "sha256")) str = &out.sha256;
    else if (!strcmp(k, "key_id")) str = &out.keyId;
    else if (!strcmp(k, "created_at")) str = &out.createdAt;
    else if (!strcmp(k, "security_version")) integer = &out.securityVersion;
    else if (!strcmp(k, "size")) integer = &out.size;
    else if (!strcmp(k, "v")) {
      if (!v.is<int>()) return InvalidManifest;
      out.v = v.as<int>();
      continue;
    } else {
      return InvalidManifest;
    }
    if (str) {
      if (!v.is<const char*>()) return InvalidManifest;
      *str = v.as<const char*>();
    } else {
      if (!v.is<int64_t>()) return InvalidManifest;
      *integer = v.as<int64_t>();
    }
  }
  if (const char* e = edgeOtaValidate(out)) return e;
  std::string canonical = edgeOtaCanonical(out);
  if (canonical.size() != len || memcmp(canonical.data(), raw, len) != 0) return NotCanonical;
  return nullptr;
}

bool edgeOtaBase64Decode(const char* in, size_t len, std::string& out) {
  out.clear();
  std::string clean;
  clean.reserve(len);
  for (size_t i = 0; i < len; ++i)
    if (in[i] != '\r' && in[i] != '\n') clean += in[i];
  if (clean.size() % 4 != 0) return false;
  for (size_t i = 0; i < clean.size(); i += 4) {
    int v[4];
    int pad = 0;
    for (int j = 0; j < 4; ++j) {
      char c = clean[i + j];
      if (c == '=') {
        // Padding only in the last quantum, only in its last one or two places, and nothing but padding after it.
        if (i + 4 != clean.size() || j < 2) return false;
        ++pad;
        v[j] = 0;
        continue;
      }
      if (pad) return false;
      v[j] = b64Value(c);
      if (v[j] < 0) return false;
    }
    uint32_t n = (uint32_t)v[0] << 18 | (uint32_t)v[1] << 12 | (uint32_t)v[2] << 6 | (uint32_t)v[3];
    out += (char)(n >> 16);
    if (pad < 2) out += (char)((n >> 8) & 0xff);
    if (pad < 1) out += (char)(n & 0xff);
  }
  return true;
}

bool edgeOtaParsePublicKey(const char* pem, EdgeOtaKey& out) {
  out = EdgeOtaKey();
  if (!pem) return false;
  size_t len = strlen(pem);
  if (len == 0 || len > kMaxPublicKeyPemBytes || !strstr(pem, "-----BEGIN PUBLIC KEY-----")) return false;
  EDGE_OTA_PSA_INIT();
  mbedtls_pk_context pk;
  mbedtls_pk_init(&pk);
  // The PEM form needs the terminating NUL counted in the length.
  bool ok = mbedtls_pk_parse_public_key(&pk, reinterpret_cast<const unsigned char*>(pem), len + 1) == 0;
  unsigned char buf[160];
  int n = ok ? mbedtls_pk_write_pubkey_der(&pk, buf, sizeof buf) : -1;
  mbedtls_pk_free(&pk);
  if (n != (int)kP256SpkiBytes) return false;
  const unsigned char* der = buf + sizeof buf - n;  // written at the end of the buffer
  if (memcmp(der, kP256SpkiPrefix, sizeof kP256SpkiPrefix) != 0 || der[sizeof kP256SpkiPrefix] != 0x04) return false;
  unsigned char digest[32];
  if (!sha256(der, (size_t)n, digest)) return false;
  out.der.assign(reinterpret_cast<const char*>(der), (size_t)n);
  out.id = "k_" + hex(digest, 8);
  return true;
}

bool edgeOtaVerifySignature(const EdgeOtaKey& key, const char* msg, size_t msgLen, const std::string& sig) {
  if (key.der.size() != kP256SpkiBytes || sig.empty() || sig.size() > 80) return false;
  unsigned char digest[32];
  if (!sha256(reinterpret_cast<const unsigned char*>(msg), msgLen, digest)) return false;
  mbedtls_pk_context pk;
  mbedtls_pk_init(&pk);
  bool ok = mbedtls_pk_parse_public_key(&pk, reinterpret_cast<const unsigned char*>(key.der.data()), key.der.size()) == 0 &&
            mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, digest, sizeof digest,
                              reinterpret_cast<const unsigned char*>(sig.data()), sig.size()) == 0;
  mbedtls_pk_free(&pk);
  return ok;
}

static bool decodeSig(const char* sigB64, std::string& sig) {
  size_t n = sigB64 ? strlen(sigB64) : 0;
  return n > 0 && n <= kMaxSignatureB64 && edgeOtaBase64Decode(sigB64, n, sig);
}

const char* edgeOtaVerifyPlatform(const EdgeOtaKey& key, const char* manifest, size_t len, const char* sigB64) {
  EdgeOtaManifest m;
  if (const char* e = edgeOtaParseManifest(manifest, len, m)) return e;
  if (m.keyId != key.id) return UntrustedKey;
  std::string sig;
  if (!decodeSig(sigB64, sig)) return BadSignature;
  if (!edgeOtaVerifySignature(key, manifest, len, sig)) return BadSignature;
  return nullptr;
}

const char* edgeOtaCheckOffer(const EdgeOtaDeviceInfo& dev, const char* manifest, size_t len, const char* sigB64,
                              EdgeOtaManifest& out) {
  out = EdgeOtaManifest();
  if (!manifest || len == 0 || len > kMaxManifestBytes) return InvalidManifest;
  std::string keyId;
  {
    JsonDocument d;
    if (deserializeJson(d, manifest, len, DeserializationOption::NestingLimit(2)) || !d["key_id"].is<const char*>())
      return InvalidManifest;
    keyId = d["key_id"].as<const char*>();
  }
  const EdgeOtaKey* key = nullptr;
  if (!trusted(dev, keyId, &key)) return UntrustedKey;
  std::string sig;
  if (!decodeSig(sigB64, sig) || !edgeOtaVerifySignature(*key, manifest, len, sig)) return BadSignature;
  if (edgeOtaParseManifest(manifest, len, out)) return InvalidManifest;  // not_canonical too: one code on the device
  if (out.product != dev.product) return WrongProduct;
  if (out.target != dev.target) return WrongTarget;
  if (out.securityVersion < dev.securityVersion) return SecurityVersionTooLow;
  if (out.size > (int64_t)dev.slotBytes) return TooLarge;
  return nullptr;
}

EdgeOtaSha256::EdgeOtaSha256() {}

EdgeOtaSha256::~EdgeOtaSha256() {
  if (_ctx) {
    mbedtls_md_free(static_cast<mbedtls_md_context_t*>(_ctx));
    delete static_cast<mbedtls_md_context_t*>(_ctx);
  }
}

bool EdgeOtaSha256::begin() {
  EDGE_OTA_PSA_INIT();
  if (_ctx) {
    mbedtls_md_free(static_cast<mbedtls_md_context_t*>(_ctx));
  } else {
    _ctx = new mbedtls_md_context_t;
  }
  mbedtls_md_context_t* c = static_cast<mbedtls_md_context_t*>(_ctx);
  mbedtls_md_init(c);
  const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  _ok = info && mbedtls_md_setup(c, info, 0) == 0 && mbedtls_md_starts(c) == 0;
  return _ok;
}

bool EdgeOtaSha256::update(const uint8_t* data, size_t len) {
  if (!_ok) return false;
  _ok = mbedtls_md_update(static_cast<mbedtls_md_context_t*>(_ctx), data, len) == 0;
  return _ok;
}

std::string EdgeOtaSha256::finishHex() {
  unsigned char digest[32];
  if (!_ok || mbedtls_md_finish(static_cast<mbedtls_md_context_t*>(_ctx), digest) != 0) return "";
  _ok = false;
  return hex(digest, sizeof digest);
}

#endif  // EDGE_OTA_SUPPORTED

#endif  // EDGE_WITH_JSON

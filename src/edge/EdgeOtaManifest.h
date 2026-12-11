// AgentRuntime Edge device library - signed firmware manifests (over-the-air updates, Phase 5 part C).
// SPDX-License-Identifier: MIT
//
// A firmware image comes with a manifest: canonical JSON with exactly these keys, in byte order of their names, no
// whitespace, integers in plain decimal:
//
//   {"created_at":"2026-12-11T10:00:00Z","key_id":"k_0b9343b0651d6ce5","product":"pump-ctl","security_version":3,
//    "sha256":"<64 hex>","size":1183744,"target":"esp32","v":1,"version":"1.4.0"}
//
// signed with ECDSA P-256 over SHA-256 of the manifest bytes (ASN.1 DER, sent base64). The workspace keeps the private
// key; the firmware trusts up to two public keys (key changeover). The same rules run on the platform (control-service
// internal/edge/firmware.go) and in the CLI; test/vectors/ota_vectors.json keeps all three in agreement.
//
// Crypto is mbedTLS through APIs present in both mbedTLS 3.6 (Arduino-ESP32 core 3.x, the host tests) and 4.x
// (core 4.0): mbedtls_pk_parse_public_key, mbedtls_pk_write_pubkey_der, mbedtls_pk_verify and mbedtls_md (SHA-256).
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <string>

// Over-the-air updates are built for ESP32 (and the host tests). Other boards compile the files empty.
#ifndef EDGE_OTA_SUPPORTED
#if !defined(ARDUINO) || defined(ARDUINO_ARCH_ESP32)
#define EDGE_OTA_SUPPORTED 1
#else
#define EDGE_OTA_SUPPORTED 0
#endif
#endif

namespace EdgeOtaCodes {
// Refusal codes, shared with the platform (ota_status "error").
static const char* const InvalidManifest = "invalid_manifest";
static const char* const NotCanonical = "not_canonical";  // platform checks only; the device reports invalid_manifest
static const char* const BadSignature = "bad_signature";
static const char* const UntrustedKey = "untrusted_key";
static const char* const WrongProduct = "wrong_product";
static const char* const WrongTarget = "wrong_target";
static const char* const SecurityVersionTooLow = "security_version_too_low";
static const char* const TooLarge = "too_large";
static const char* const LowMemory = "low_memory";
static const char* const DownloadFailed = "download_failed";
static const char* const HashMismatch = "hash_mismatch";
static const char* const WriteFailed = "write_failed";
static const char* const Cancelled = "cancelled";
}  // namespace EdgeOtaCodes

namespace EdgeOtaLimits {
static const size_t kMaxManifestBytes = 1024;
static const size_t kMaxSignatureB64 = 128;
static const int64_t kMaxImageBytes = 16 << 20;
static const int64_t kMaxSecurityVersion = 2147483647;
static const size_t kMaxPublicKeyPemBytes = 4096;
}  // namespace EdgeOtaLimits

struct EdgeOtaManifest {
  int v = 0;
  std::string product, target, version, sha256, keyId, createdAt;
  int64_t securityVersion = 0;
  int64_t size = 0;
};

// The canonical JSON of a manifest (no validation).
std::string edgeOtaCanonical(const EdgeOtaManifest& m);

// Checks every field (invalid_manifest) and returns nullptr when valid.
const char* edgeOtaValidate(const EdgeOtaManifest& m);

// Parses a manifest exactly as signed: a JSON object with only the nine keys, every field valid, and byte-for-byte
// canonical. Returns nullptr, invalid_manifest or not_canonical.
const char* edgeOtaParseManifest(const char* raw, size_t len, EdgeOtaManifest& out);

// A trusted public key: the DER SubjectPublicKeyInfo of an uncompressed P-256 key and its id
// ("k_" + the first 16 hex characters of SHA-256 of the DER).
struct EdgeOtaKey {
  std::string id;
  std::string der;
};

// Reads one PEM "PUBLIC KEY" block that must be ECDSA on P-256. False when it is not.
bool edgeOtaParsePublicKey(const char* pem, EdgeOtaKey& out);

// Standard base64 with padding (Go's base64.StdEncoding: CR and LF are ignored, nothing else). False when invalid.
bool edgeOtaBase64Decode(const char* in, size_t len, std::string& out);

// ECDSA P-256 / SHA-256 over `msg` with the DER signature `sig`.
bool edgeOtaVerifySignature(const EdgeOtaKey& key, const char* msg, size_t msgLen, const std::string& sig);

// The platform's check (control-service VerifyManifest after ParseManifest), for the shared vectors: manifest
// (invalid_manifest, not_canonical), then key_id equals this key (untrusted_key), then signature (bad_signature).
const char* edgeOtaVerifyPlatform(const EdgeOtaKey& key, const char* manifest, size_t len, const char* sigB64);

// What the device is, for the offer checks.
struct EdgeOtaDeviceInfo {
  std::string product, target;
  const EdgeOtaKey* keys = nullptr;
  size_t keyCount = 0;
  int64_t securityVersion = 0;  // the stored (highest confirmed) one
  uint32_t slotBytes = 0;
};

// The device's checks of an offer, in order (EDGE_PHASE5_SPEC.md D14): key_id trusted (untrusted_key), signature
// over the exact manifest bytes (bad_signature), the manifest valid and canonical (invalid_manifest), product
// (wrong_product), target (wrong_target), security_version not lower than the stored one (security_version_too_low),
// size fits the slot (too_large). A manifest that is not even a JSON object with a key_id is invalid_manifest first.
// Returns nullptr and fills `out` when the offer may be installed.
const char* edgeOtaCheckOffer(const EdgeOtaDeviceInfo& dev, const char* manifest, size_t len, const char* sigB64,
                              EdgeOtaManifest& out);

// SHA-256 computed while the image streams in.
class EdgeOtaSha256 {
 public:
  EdgeOtaSha256();
  ~EdgeOtaSha256();
  bool begin();
  bool update(const uint8_t* data, size_t len);
  // Lowercase hex of the digest; "" on error.
  std::string finishHex();

 private:
  EdgeOtaSha256(const EdgeOtaSha256&) = delete;
  EdgeOtaSha256& operator=(const EdgeOtaSha256&) = delete;
  void* _ctx = nullptr;  // mbedtls_md_context_t
  bool _ok = false;
};

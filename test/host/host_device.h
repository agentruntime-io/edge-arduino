// The host conformance client's test device, shared by its two builds: the full build (JSON v2, host_client.cpp) and
// the Lite build (compact codec, host_lite.cpp). PORTING.md section 4 lists the client flags.
#pragma once

#include <stdint.h>

#include <string>

struct HostClientOptions {
  std::string host = "127.0.0.1";
  std::string key = "are_ep_conformance_localtest";
  int port = 8787;
  int seconds = 4000;
  bool burst = true;          // 100 events after the first welcome (check 8)
  bool compactChecks = false;  // --compact-checks: resource "types" (echo, mixed, big)
  bool reliability = false;    // --reliability: the reliability device (full build only)
  int profile = 0;             // --profile N: announce profile N instead of the capability document
  std::string profileHash;     // --profile-hash HEX: instead of the pinned hash
  int maxRx = 0;               // --max-rx N: hello max_rx (0 = the build's cap)
};

// Runs the test device on the Lite build (--codec compact). Returns the process exit code.
int runLite(const HostClientOptions& o);

// Parses 16 hex characters into 8 bytes; false when it is not that.
inline bool parseHash8(const std::string& hex, uint8_t out[8]) {
  if (hex.size() != 16) return false;
  for (int i = 0; i < 8; ++i) {
    int v = 0;
    for (int k = 0; k < 2; ++k) {
      char c = hex[2 * i + k];
      int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
      if (d < 0) return false;
      v = v * 16 + d;
    }
    out[i] = (uint8_t)v;
  }
  return true;
}

// The declarations of the dynamic description (the same in both builds). Resource "types" declares echo, mixed and
// big in that order: in dynamic compact mode the document's order numbers them 1, 2, 3, as profile 901 does.
namespace HostSchemas {
inline const char* const kSetRelay =
    R"({"type":"object","properties":{"on":{"type":"boolean"}},"required":["on"],"additionalProperties":false})";
inline const char* const kButton = R"({"type":"object","properties":{"count":{"type":"integer"}}})";
inline const char* const kRelayState = R"({"type":"object","properties":{"relay":{"type":"boolean"}}})";
inline const char* const kEcho =
    R"({"type":"object","properties":{"b":{"type":"boolean"},"i":{"type":"integer"},"i8":{"type":"integer"},)"
    R"("i16":{"type":"integer"},"i32":{"type":"integer"},"i64":{"type":"integer"},"u":{"type":"integer","minimum":0},)"
    R"("u8":{"type":"integer","minimum":0},"u16":{"type":"integer","minimum":0},"u32":{"type":"integer","minimum":0},)"
    R"("u64":{"type":"integer","minimum":0},"f":{"type":"number"},"f32":{"type":"number"},"f64":{"type":"number"},)"
    R"("s":{"type":"string"},"by":{"type":"string","contentEncoding":"base64"},)"
    R"("e":{"type":"string","enum":["off","auto","on"]},"arr":{"type":"array","items":{"type":"integer"}},)"
    R"("obj":{"type":"object","properties":{"x":{"type":"integer"},"label":{"type":"string"}}},"any":{}},)"
    R"("required":["b"]})";
inline const char* const kMixed = R"({"type":"object"})";
inline const char* const kBig =
    R"({"type":"object","properties":{"bytes":{"type":"integer","minimum":0}},"required":["bytes"]})";
}  // namespace HostSchemas

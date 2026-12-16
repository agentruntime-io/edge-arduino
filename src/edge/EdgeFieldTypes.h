// AgentRuntime Edge - field types and lookups in a device profile's tables, for both builds.
// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "EdgeApi.h"
#include "EdgeProfile.h"

// A string or byte string inside a received value (not NUL-terminated; valid while the handler runs).
struct EdgeStr {
  const char* p = nullptr;
  size_t len = 0;
  bool equals(const char* s) const { return p && strlen(s) == len && memcmp(p, s, len) == 0; }
  // Copies into buf (NUL-terminated, cut to cap - 1); returns buf.
  const char* copy(char* buf, size_t cap) const {
    size_t n = len < cap ? len : cap - 1;
    if (n) memcpy(buf, p, n);
    buf[n] = 0;
    return buf;
  }
};

namespace edgecodec {
inline namespace EDGE_API_NS {

inline uint8_t fixedWidth(uint8_t t) {
  switch (t) {
    case EdgeT_Bool:
    case EdgeT_I8:
    case EdgeT_U8:
    case EdgeT_Enum:
      return 1;
    case EdgeT_I16:
    case EdgeT_U16:
      return 2;
    case EdgeT_I32:
    case EdgeT_U32:
    case EdgeT_F32:
      return 4;
    case EdgeT_I64:
    case EdgeT_U64:
    case EdgeT_F64:
      return 8;
  }
  return 0;
}

// Sets of field types as bit masks.
static const uint32_t kSignedTypes = 1u << EdgeT_I8 | 1u << EdgeT_I16 | 1u << EdgeT_I32 | 1u << EdgeT_I64 | 1u << EdgeT_Int;
static const uint32_t kUnsignedTypes =
    1u << EdgeT_U8 | 1u << EdgeT_U16 | 1u << EdgeT_U32 | 1u << EdgeT_U64 | 1u << EdgeT_Uint | 1u << EdgeT_Enum;
static const uint32_t kFloatTypes = 1u << EdgeT_F32 | 1u << EdgeT_F64 | 1u << EdgeT_Float;
static const uint32_t kAnyTypes = 1u | 1u << EdgeT_Any;  // 0: no profile
inline bool isSigned(uint8_t t) { return kSignedTypes >> t & 1; }
inline bool isUnsigned(uint8_t t) { return kUnsignedTypes >> t & 1; }
inline bool isFloat(uint8_t t) { return kFloatTypes >> t & 1; }

// An integer (the bits of an int64 when neg, else a uint64) fits the integer type t.
inline bool fitsInt(uint8_t t, uint64_t u, bool neg) {
  uint8_t w = t == EdgeT_Int || t == EdgeT_Uint ? 8 : fixedWidth(t);
  if (neg) u = ~u;  // -1 - value
  return isUnsigned(t) ? !neg && (w == 8 || u >> (8 * w) == 0) : u >> (8 * w - 1) == 0;
}

inline const EdgeFieldSpec* fieldByName(const EdgeValueSpec* spec, const char* name, size_t len) {
  if (!spec || !name) return nullptr;
  for (uint8_t i = 0; i < spec->count; ++i) {
    const char* n = spec->fields[i].name;
    if (n && strlen(n) == len && memcmp(n, name, len) == 0) return &spec->fields[i];
  }
  return nullptr;
}
inline const EdgeFieldSpec* fieldByNumber(const EdgeValueSpec* spec, uint8_t n) {
  if (!spec) return nullptr;
  for (uint8_t i = 0; i < spec->count; ++i)
    if (spec->fields[i].n == n) return &spec->fields[i];
  return nullptr;
}
// The full build only: see EDGE_PROFILE_DETAILS.
inline const EdgeFieldDetail* detailOf(const EdgeProfileRef* p, const EdgeFieldSpec* f) {
  if (!p || !f) return nullptr;
  for (uint16_t i = 0; i < p->detailCount; ++i)
    if (p->details[i].field == f) return &p->details[i];
  return nullptr;
}

}  // inline namespace EDGE_API_NS
}  // namespace edgecodec

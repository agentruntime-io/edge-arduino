// AgentRuntime Edge - received values in the Lite build: read in place from the compact protocol's CBOR and fixed values.
// SPDX-License-Identifier: MIT
//
// EdgeArgs and EdgeArray (EdgeFields.h) are the public side. EdgeJsonValues.h is the full build's counterpart.
#pragma once

#include "../EdgeFieldTypes.h"
#include "EdgeCbor.h"

namespace edgecodec {
inline namespace EDGE_API_NS {

struct Map;
struct List;

// One value found in a received map, array or fixed value.
struct Value {
  bool found = false;
  bool fixed = false;
  uint8_t type = 0;  // fixed: the field's type
  const EdgeFieldSpec* spec = nullptr;
  const uint8_t* at = nullptr;   // fixed: the value bytes; CBOR: the item
  const uint8_t* end = nullptr;  // CBOR: the end of the surrounding value
  size_t len = 0;                // fixed strings: length
  CborItem item;                 // CBOR: the value's head

  static uint64_t be(const uint8_t* p, size_t w) {
    uint64_t u = 0;
    for (size_t i = 0; i < w; ++i) u = (u << 8) | p[i];
    return u;
  }
  bool there() const { return found && !(item.major == 7 && item.info == 22); }
  bool asBool(bool def) const {
    if (!found) return def;
    if (fixed) return type == EdgeT_Bool ? at[0] != 0 : def;
    if (item.major == 7 && (item.info == 20 || item.info == 21)) return item.info == 21;
    return def;
  }
  int64_t asInt(int64_t def) const {
    if (!found) return def;
    if (fixed) {
      if (isFloat(type)) return (int64_t)asFloat(0);
      if (!isSigned(type) && !isUnsigned(type)) return def;
      size_t w = fixedWidth(type);
      uint64_t u = be(at, w);
      if (isSigned(type) && w < 8) {
        int shift = 64 - 8 * (int)w;
        return (int64_t)(u << shift) >> shift;
      }
      return (int64_t)u;
    }
    if (item.major == 0) return (int64_t)item.arg;
    if (item.major == 1) return -1 - (int64_t)item.arg;
    double d;
    if (cborNumber(item, d)) return (int64_t)d;
    return def;
  }
  double asFloat(double def) const {
    if (!found) return def;
    if (fixed) {
      if (type == EdgeT_F32) {
        uint32_t u = (uint32_t)be(at, 4);
        float f;
        memcpy(&f, &u, 4);
        return f;
      }
      if (type == EdgeT_F64) {
        uint64_t u = be(at, 8);
        double d;
        memcpy(&d, &u, 8);
        return d;
      }
      if (isSigned(type)) return (double)asInt(0);
      return isUnsigned(type) ? (double)(uint64_t)asInt(0) : def;
    }
    double d;
    return cborNumber(item, d) ? d : def;
  }
  EdgeStr asStr() const { return chars(EdgeT_Str, 3); }
  // Bytes; text too, for a device described in the sketch.
  EdgeStr asBytes() const { return chars(EdgeT_Bytes, 2); }
  EdgeStr chars(uint8_t fixedType, uint8_t major) const {
    EdgeStr s;
    if (!found) return s;
    if (fixed) {
      if (type == fixedType) s.p = (const char*)at, s.len = len;
    } else if (item.major == 3 || item.major == major) {
      s.p = (const char*)item.data;
      s.len = (size_t)item.arg;
    }
    return s;
  }
  // The whole CBOR item; false for a fixed value.
  bool raw(const uint8_t** p, size_t* n) const {
    if (!found || fixed) return false;
    CborReader r(at, (size_t)(end - at));
    if (!r.skip()) return false;
    *p = at;
    *n = r.pos();
    return true;
  }
  inline Map map(const EdgeProfileRef* profile) const;
  inline List list(const EdgeProfileRef* profile) const;
};

// A received object: a CBOR map, or a profile's fixed value.
struct Map {
  const uint8_t* p = nullptr;
  size_t n = 0;
  const EdgeValueSpec* spec = nullptr;
  const EdgeProfileRef* profile = nullptr;

  Map() {}
  Map(const uint8_t* data, size_t len, const EdgeValueSpec* s, const EdgeProfileRef* pr)
      : p(data), n(len), spec(s), profile(pr) {}

  // The whole object as one value.
  Value self() const {
    Value v;
    CborReader r(p, n);
    if (!p || (spec && spec->fixed) || !r.next(v.item)) return v;
    v.found = true, v.at = p, v.end = p + n;
    return v;
  }
  Value find(uint8_t number, const char* name) const {
    Value l;
    if (!p) return l;
    size_t nameLen = name ? strlen(name) : 0;
    const EdgeFieldSpec* want = name ? fieldByName(spec, name, nameLen) : fieldByNumber(spec, number);
    if (spec && spec->fixed) {
      if (!want) return l;
      uint8_t optional = 0;
      for (uint8_t i = 0; i < spec->count; ++i)
        if (!(spec->fields[i].flags & kEdgeFieldRequired)) ++optional;
      size_t pos = (optional + 7) / 8, oi = 0;
      if (pos > n) return l;
      for (uint8_t i = 0; i < spec->count; ++i) {
        const EdgeFieldSpec& f = spec->fields[i];
        bool present = true;
        if (!(f.flags & kEdgeFieldRequired)) {
          present = (p[oi / 8] >> (oi % 8)) & 1;
          ++oi;
        }
        if (!present) continue;
        size_t w = fixedWidth(f.type), len = 0, off = pos;
        if (f.type == EdgeT_Str || f.type == EdgeT_Bytes) {
          if (pos >= n) return l;
          len = p[pos];
          off = pos + 1;
          w = 1 + len;
        }
        if (pos + w > n) return l;
        if (&f == want) {
          l.found = true;
          l.fixed = true;
          l.type = f.type;
          l.at = p + off;
          l.len = len;
          return l;
        }
        pos += w;
      }
      return l;
    }
    // CBOR map: keys are field numbers (typed) or names.
    CborReader r(p, n);
    CborItem m;
    if (!r.next(m) || m.major != 5) return l;
    for (uint64_t i = 0; i < m.arg; ++i) {
      CborItem k;
      if (!r.next(k)) return l;
      bool match = false;
      if (k.major == 0) {
        match = want ? k.arg == want->n : (!name && k.arg == number);
      } else if (k.major == 3 && name) {
        match = k.arg == nameLen && memcmp(k.data, name, nameLen) == 0;
      }
      size_t at = r.pos();
      if (match) {
        if (!r.next(l.item)) return l;
        l.found = true;
        l.spec = want;
        l.at = p + at;
        l.end = p + n;
        return l;
      }
      if (!r.skip()) return l;
    }
    return l;
  }
};

// A received array.
struct List {
  const uint8_t* p = nullptr;
  size_t n = 0, count = 0;
  const EdgeProfileRef* profile = nullptr;

  size_t length() const { return count; }
  Value self() const {
    Value v;
    CborReader r(p, n);
    if (!p || !r.next(v.item)) return v;
    v.found = true, v.at = p, v.end = p + n;
    return v;
  }
  Value at(size_t i) const {
    Value v;
    if (i >= count) return v;
    CborReader r(p, n);
    CborItem head;
    if (!r.next(head)) return v;
    while (i--)
      if (!r.skip()) return v;
    size_t pos = r.pos();
    if (!r.next(v.item)) return v;
    v.found = true, v.at = p + pos, v.end = p + n;
    return v;
  }
};

inline Map Value::map(const EdgeProfileRef* profile) const {
  const uint8_t* p;
  size_t n;
  if (!found || fixed || item.major != 5 || !raw(&p, &n)) return Map();
  return Map(p, n, nullptr, profile);  // its keys are field numbers, or names in a value of type any
}
inline List Value::list(const EdgeProfileRef* profile) const {
  List l;
  if (!found || fixed || item.major != 4 || !raw(&l.p, &l.n)) return List();
  l.count = (size_t)item.arg;
  l.profile = profile;
  return l;
}

// False when an enum, or an item of an array of enums, has a value the sketch's profile header does not know: the
// platform has a newer version of the profile.
inline bool enumsKnown(const uint8_t* p, size_t n, const EdgeValueSpec& spec) {
  Map m(p, n, &spec, nullptr);
  for (uint8_t i = 0; i < spec.count; ++i) {
    const EdgeFieldSpec& f = spec.fields[i];
    if (!f.maxLen || (f.type != EdgeT_Enum && f.type != EdgeT_Array)) continue;
    Value v = m.find(f.n, nullptr);
    if (!v.found) continue;
    if (f.type == EdgeT_Enum) {
      if ((v.fixed ? *v.at : v.item.arg) >= f.maxLen) return false;
      continue;
    }
    CborReader r(v.at, (size_t)(v.end - v.at));
    CborItem x;
    if (!r.next(x) || x.major != 4) return false;
    for (uint64_t k = x.arg; k; --k)
      if (!r.next(x) || x.arg >= f.maxLen) return false;
  }
  return true;
}

}  // inline namespace EDGE_API_NS
}  // namespace edgecodec

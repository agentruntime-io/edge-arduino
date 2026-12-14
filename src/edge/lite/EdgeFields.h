// AgentRuntime Edge Lite - typed values: EdgeArgs (read) and EdgeFields (write).
// SPDX-License-Identifier: MIT
//
// One API for every encoding (spec 6.1): a field is addressed by its number (profile) or its name (profile or
// dynamic description). EdgeArgs reads a received value in place: a CBOR map (keys = field numbers or names) or the
// fixed positional encoding of a profile value. EdgeFields<N> collects values in an N-byte buffer on the stack and
// writes them in the encoding the session needs when the frame is built.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "EdgeCbor.h"
#include "EdgeLiteConfig.h"
#include "EdgeProfile.h"

// A string or byte string inside a received frame (not NUL-terminated).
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

namespace edgelite {

inline bool fixedType(uint8_t t) { return t != EdgeT_Int && t != EdgeT_Uint && t != EdgeT_Float && t < EdgeT_Array; }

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

inline bool isSigned(uint8_t t) { return t == EdgeT_I8 || t == EdgeT_I16 || t == EdgeT_I32 || t == EdgeT_I64 || t == EdgeT_Int; }
inline bool isUnsigned(uint8_t t) { return t == EdgeT_U8 || t == EdgeT_U16 || t == EdgeT_U32 || t == EdgeT_U64 || t == EdgeT_Uint || t == EdgeT_Enum; }

inline int64_t signedMin(uint8_t t) {
  switch (t) {
    case EdgeT_I8:
      return -128;
    case EdgeT_I16:
      return -32768;
    case EdgeT_I32:
      return -2147483648LL;
  }
  return INT64_MIN;
}
inline int64_t signedMax(uint8_t t) {
  switch (t) {
    case EdgeT_I8:
      return 127;
    case EdgeT_I16:
      return 32767;
    case EdgeT_I32:
      return 2147483647LL;
  }
  return INT64_MAX;
}
inline uint64_t unsignedMax(uint8_t t) {
  switch (t) {
    case EdgeT_U8:
    case EdgeT_Enum:
      return 0xFF;
    case EdgeT_U16:
      return 0xFFFF;
    case EdgeT_U32:
      return 0xFFFFFFFFull;
  }
  return UINT64_MAX;
}

inline const EdgeFieldSpec* fieldByName(const EdgeValueSpec* spec, const char* name) {
  if (!spec || !name) return nullptr;
  for (uint8_t i = 0; i < spec->count; ++i)
    if (spec->fields[i].name && strcmp(spec->fields[i].name, name) == 0) return &spec->fields[i];
  return nullptr;
}
inline const EdgeFieldSpec* fieldByNumber(const EdgeValueSpec* spec, uint8_t n) {
  if (!spec) return nullptr;
  for (uint8_t i = 0; i < spec->count; ++i)
    if (spec->fields[i].n == n) return &spec->fields[i];
  return nullptr;
}

}  // namespace edgelite

class EdgeArgs {
 public:
  EdgeArgs() {}
  EdgeArgs(const uint8_t* p, size_t n, const EdgeValueSpec* spec) : _p(p), _n(n), _spec(spec) {}

  bool has(uint8_t n) const { return locate(n, nullptr).found; }
  bool has(const char* name) const { return locate(0, name).found; }

  bool getBool(uint8_t n, bool def = false) const { return boolAt(locate(n, nullptr), def); }
  bool getBool(const char* name, bool def = false) const { return boolAt(locate(0, name), def); }
  int64_t getInt(uint8_t n, int64_t def = 0) const { return intAt(locate(n, nullptr), def); }
  int64_t getInt(const char* name, int64_t def = 0) const { return intAt(locate(0, name), def); }
  uint64_t getUint(uint8_t n, uint64_t def = 0) const { return (uint64_t)intAt(locate(n, nullptr), (int64_t)def); }
  uint64_t getUint(const char* name, uint64_t def = 0) const { return (uint64_t)intAt(locate(0, name), (int64_t)def); }
  double getFloat(uint8_t n, double def = 0) const { return floatAt(locate(n, nullptr), def); }
  double getFloat(const char* name, double def = 0) const { return floatAt(locate(0, name), def); }
  EdgeStr getString(uint8_t n) const { return strAt(locate(n, nullptr)); }
  EdgeStr getString(const char* name) const { return strAt(locate(0, name)); }
  EdgeStr getBytes(uint8_t n) const { return strAt(locate(n, nullptr)); }
  // An enum is its value index (profile); a dynamic device gets enum values as strings (getString).
  int getEnum(uint8_t n, int def = -1) const { return (int)intAt(locate(n, nullptr), def); }
  int getEnum(const char* name, int def = -1) const { return (int)intAt(locate(0, name), def); }

  // One field's encoded CBOR item (arrays, objects, any, or any field of a CBOR value): *p points into the frame,
  // valid during the handler. False when the field is absent or the value is fixed-encoded (no CBOR items).
  bool getRaw(uint8_t n, const uint8_t** p, size_t* len) const { return rawAt(locate(n, nullptr), p, len); }
  bool getRaw(const char* name, const uint8_t** p, size_t* len) const { return rawAt(locate(0, name), p, len); }

  // The raw value bytes, for decoders of nested values (arrays, objects): a CBOR item.
  const uint8_t* data() const { return _p; }
  size_t size() const { return _n; }

 private:
  struct Loc {
    bool found = false;
    bool fixed = false;
    uint8_t type = 0;
    const uint8_t* at = nullptr;  // fixed: the value bytes; CBOR: the item
    size_t len = 0;               // fixed strings: length
    edgelite::CborItem item;      // CBOR: the value's head
  };

  Loc locate(uint8_t n, const char* name) const {
    using namespace edgelite;
    Loc l;
    if (!_p) return l;
    const EdgeFieldSpec* want = name ? fieldByName(_spec, name) : fieldByNumber(_spec, n);
    if (_spec && _spec->fixed) {
      if (!want) return l;
      uint8_t optional = 0;
      for (uint8_t i = 0; i < _spec->count; ++i)
        if (!(_spec->fields[i].flags & kEdgeFieldRequired)) ++optional;
      size_t pos = (optional + 7) / 8, oi = 0;
      if (pos > _n) return l;
      for (uint8_t i = 0; i < _spec->count; ++i) {
        const EdgeFieldSpec& f = _spec->fields[i];
        bool present = true;
        if (!(f.flags & kEdgeFieldRequired)) {
          present = (_p[oi / 8] >> (oi % 8)) & 1;
          ++oi;
        }
        if (!present) continue;
        size_t w = fixedWidth(f.type), len = 0, off = pos;
        if (f.type == EdgeT_Str || f.type == EdgeT_Bytes) {
          if (pos >= _n) return l;
          len = _p[pos];
          off = pos + 1;
          w = 1 + len;
        }
        if (pos + w > _n) return l;
        if (&f == want) {
          l.found = true;
          l.fixed = true;
          l.type = f.type;
          l.at = _p + off;
          l.len = len;
          return l;
        }
        pos += w;
      }
      return l;
    }
    // CBOR map: keys are field numbers (typed) or names.
    CborReader r(_p, _n);
    CborItem m;
    if (!r.next(m) || m.major != 5) return l;
    for (uint64_t i = 0; i < m.arg; ++i) {
      CborItem k;
      if (!r.next(k)) return l;
      bool match = false;
      if (k.major == 0) {
        match = want ? k.arg == want->n : (!name && k.arg == n);
      } else if (k.major == 3 && name) {
        match = k.arg == strlen(name) && memcmp(k.data, name, (size_t)k.arg) == 0;
      }
      size_t at = r.pos();
      if (match) {
        if (!r.next(l.item)) return l;
        l.found = true;
        l.type = want ? want->type : 0;
        l.at = _p + at;
        return l;
      }
      if (!r.skip()) return l;
    }
    return l;
  }

  static uint64_t be(const uint8_t* p, size_t w) {
    uint64_t u = 0;
    for (size_t i = 0; i < w; ++i) u = (u << 8) | p[i];
    return u;
  }

  bool boolAt(const Loc& l, bool def) const {
    if (!l.found) return def;
    if (l.fixed) return l.at[0] != 0;
    if (l.item.major == 7 && (l.item.info == 20 || l.item.info == 21)) return l.item.info == 21;
    return def;
  }
  int64_t intAt(const Loc& l, int64_t def) const {
    using namespace edgelite;
    if (!l.found) return def;
    if (l.fixed) {
      size_t w = fixedWidth(l.type);
      uint64_t u = be(l.at, w);
      if (isSigned(l.type) && w < 8) {
        int shift = 64 - 8 * (int)w;
        return (int64_t)(u << shift) >> shift;
      }
      return (int64_t)u;
    }
    if (l.item.major == 0) return (int64_t)l.item.arg;
    if (l.item.major == 1) return -1 - (int64_t)l.item.arg;
    double d;
    if (cborNumber(l.item, d)) return (int64_t)d;
    return def;
  }
  double floatAt(const Loc& l, double def) const {
    using namespace edgelite;
    if (!l.found) return def;
    if (l.fixed) {
      if (l.type == EdgeT_F32) {
        uint32_t u = (uint32_t)be(l.at, 4);
        float f;
        memcpy(&f, &u, 4);
        return f;
      }
      if (l.type == EdgeT_F64) {
        uint64_t u = be(l.at, 8);
        double d;
        memcpy(&d, &u, 8);
        return d;
      }
      return (double)intAt(l, 0);
    }
    double d;
    return cborNumber(l.item, d) ? d : def;
  }
  bool rawAt(const Loc& l, const uint8_t** p, size_t* len) const {
    if (!l.found || l.fixed) return false;
    edgelite::CborReader r(l.at, (size_t)(_p + _n - l.at));
    if (!r.skip()) return false;
    if (p) *p = l.at;
    if (len) *len = r.pos();
    return true;
  }
  EdgeStr strAt(const Loc& l) const {
    EdgeStr s;
    if (!l.found) return s;
    if (l.fixed) {
      s.p = (const char*)l.at;
      s.len = l.len;
    } else if (l.item.major == 2 || l.item.major == 3) {
      s.p = (const char*)l.item.data;
      s.len = (size_t)l.item.arg;
    }
    return s;
  }

  const uint8_t* _p = nullptr;
  size_t _n = 0;
  const EdgeValueSpec* _spec = nullptr;
};

// Values to send, collected in N bytes; the session writes them in the encoding it needs.
class EdgeFieldsBase {
 public:
  bool set(uint8_t n, bool v) { return put(n, nullptr, 'b', &v, 1); }
  bool set(uint8_t n, int v) { return setInt(n, nullptr, v); }
  bool set(uint8_t n, long v) { return setInt(n, nullptr, v); }
  bool set(uint8_t n, long long v) { return setInt(n, nullptr, v); }
  bool set(uint8_t n, unsigned v) { return setUint(n, nullptr, v); }
  bool set(uint8_t n, unsigned long v) { return setUint(n, nullptr, v); }
  bool set(uint8_t n, unsigned long long v) { return setUint(n, nullptr, v); }
  bool set(uint8_t n, double v) { return put(n, nullptr, 'd', &v, 8); }
  bool set(uint8_t n, const char* s) { return putStr(n, nullptr, 's', s, s ? strlen(s) : 0); }
  bool setBytes(uint8_t n, const uint8_t* p, size_t len) { return putStr(n, nullptr, 'y', (const char*)p, len); }
  bool setEnum(uint8_t n, uint8_t index) { return setUint(n, nullptr, index); }

  bool set(const char* name, bool v) { return put(0, name, 'b', &v, 1); }
  bool set(const char* name, int v) { return setInt(0, name, v); }
  bool set(const char* name, long v) { return setInt(0, name, v); }
  bool set(const char* name, long long v) { return setInt(0, name, v); }
  bool set(const char* name, unsigned v) { return setUint(0, name, v); }
  bool set(const char* name, unsigned long v) { return setUint(0, name, v); }
  bool set(const char* name, unsigned long long v) { return setUint(0, name, v); }
  bool set(const char* name, double v) { return put(0, name, 'd', &v, 8); }
  bool set(const char* name, const char* s) { return putStr(0, name, 's', s, s ? strlen(s) : 0); }
  bool setBytes(const char* name, const uint8_t* p, size_t len) { return putStr(0, name, 'y', (const char*)p, len); }
  bool setEnum(const char* name, uint8_t index) { return setUint(0, name, index); }
  // A pre-encoded CBOR item (one well-formed item of at most 65,535 bytes), for arrays, objects and any; for example
  // a field copied with EdgeArgs::getRaw. Only CBOR-encoded values take it: writing it into a fixed value fails.
  bool setRaw(uint8_t n, const uint8_t* p, size_t len) { return putRaw(n, nullptr, p, len); }
  bool setRaw(const char* name, const uint8_t* p, size_t len) { return putRaw(0, name, p, len); }

  // A failing handler says why: the text goes in the ack's error (keep the string alive: a literal).
  void fail(const char* message) { _error = message; }
  const char* failure() const { return _error; }
  void clear() { _len = 0, _over = false, _error = nullptr; }
  bool empty() const { return _len == 0; }
  bool overflow() const { return _over; }

  // Writes the values for spec (null: dynamic, text keys). mixed: undeclared names become text keys (results).
  // Returns the length; -1 when a value does not fit its field; -2 when the values do not fit: out is too small, or
  // a set() did not fit this buffer (overflow()).
  int write(const EdgeValueSpec* spec, bool mixed, uint8_t* out, size_t cap) const;

 protected:
  EdgeFieldsBase(uint8_t* buf, size_t cap) : _b(buf), _cap(cap) {}

 private:
  bool setInt(uint8_t n, const char* name, long long v) {
    int64_t x = v;
    return put(n, name, 'i', &x, 8);
  }
  bool setUint(uint8_t n, const char* name, unsigned long long v) {
    uint64_t x = v;
    return put(n, name, 'u', &x, 8);
  }
  bool putRaw(uint8_t n, const char* name, const uint8_t* p, size_t len) {
    if (len == 0 || len > 0xFFFF) return (_over = true), false;
    edgelite::CborReader r(p, len);
    if (!r.skip() || r.pos() != len) return false;  // not exactly one well-formed item
    if (!head(n, name, 'r', 2 + len)) return false;
    _b[_len++] = (uint8_t)(len >> 8);
    _b[_len++] = (uint8_t)len;
    memcpy(_b + _len, p, len);
    _len += len;
    return true;
  }
  // Entry: u8 n, u8 tag (bit 7: a name pointer follows), [const char* name], payload (b: 1, i/u/d: 8,
  // s/y: u8 len + bytes, r: u16 len + a CBOR item).
  size_t head(uint8_t n, const char* name, char tag, size_t payload) {
    size_t need = 2 + (name ? sizeof(const char*) : 0) + payload;
    if (_len + need > _cap) return (_over = true), 0;
    _b[_len++] = n;
    _b[_len++] = (uint8_t)tag | (name ? 0x80 : 0);
    if (name) memcpy(_b + _len, &name, sizeof(const char*)), _len += sizeof(const char*);
    return need;
  }
  bool put(uint8_t n, const char* name, char tag, const void* v, size_t w) {
    if (!head(n, name, tag, w)) return false;
    memcpy(_b + _len, v, w);
    _len += w;
    return true;
  }
  bool putStr(uint8_t n, const char* name, char tag, const char* s, size_t len) {
    if (len > 255) return (_over = true), false;
    if (!head(n, name, tag, 1 + len)) return false;
    _b[_len++] = (uint8_t)len;
    if (len) memcpy(_b + _len, s, len);
    _len += len;
    return true;
  }

  struct Entry {
    uint8_t n;
    const char* name;
    char tag;
    const uint8_t* v;
    size_t len;  // strings
  };
  bool entryAt(size_t& pos, Entry& e) const {
    if (pos >= _len) return false;
    e.n = _b[pos++];
    uint8_t t = _b[pos++];
    e.tag = (char)(t & 0x7F);
    e.name = nullptr;
    if (t & 0x80) memcpy(&e.name, _b + pos, sizeof(const char*)), pos += sizeof(const char*);
    if (e.tag == 's' || e.tag == 'y') {
      e.len = _b[pos++];
      e.v = _b + pos;
      pos += e.len;
    } else if (e.tag == 'r') {
      e.len = (size_t)_b[pos] << 8 | _b[pos + 1];
      pos += 2;
      e.v = _b + pos;
      pos += e.len;
    } else {
      e.len = e.tag == 'b' ? 1 : 8;
      e.v = _b + pos;
      pos += e.len;
    }
    return true;
  }
  // Resolves an entry's field in spec (by number or name).
  const EdgeFieldSpec* fieldOf(const EdgeValueSpec* spec, const Entry& e) const {
    return e.name ? edgelite::fieldByName(spec, e.name) : edgelite::fieldByNumber(spec, e.n);
  }
  bool writeCbor(edgelite::CborWriter& w, const Entry& e, uint8_t type) const;
  int writeFixed(uint8_t* out, size_t cap, size_t& len, const Entry& e, uint8_t type) const;

  uint8_t* _b;
  size_t _cap, _len = 0;
  bool _over = false;
  const char* _error = nullptr;
};

template <size_t N>
class EdgeFields : public EdgeFieldsBase {
 public:
  EdgeFields() : EdgeFieldsBase(_buf, N) {}

 private:
  uint8_t _buf[N];
};

// The result a command handler fills (EDGE_LITE_RESULT_BYTES of values, 96 by default).
typedef EdgeFields<EDGE_LITE_RESULT_BYTES> EdgeResult;

// --- EdgeFieldsBase::write ---

inline bool EdgeFieldsBase::writeCbor(edgelite::CborWriter& w, const Entry& e, uint8_t type) const {
  using namespace edgelite;
  int64_t i;
  uint64_t u;
  double d;
  switch (e.tag) {
    case 'b':
      if (type && type != EdgeT_Bool && type != EdgeT_Any) return false;
      w.boolean(e.v[0] != 0);
      return true;
    case 'i':
      memcpy(&i, e.v, 8);
      if (type && isUnsigned(type) && i < 0) return false;
      if (type && isSigned(type) && (i < signedMin(type) || i > signedMax(type))) return false;
      if (type == EdgeT_F32) return w.f32((float)i), true;
      if (type == EdgeT_F64 || type == EdgeT_Float) return w.f64((double)i), true;
      w.sint(i);
      return true;
    case 'u':
      memcpy(&u, e.v, 8);
      if (type && isUnsigned(type) && u > unsignedMax(type)) return false;
      if (type && isSigned(type) && u > (uint64_t)signedMax(type)) return false;
      if (type == EdgeT_F32) return w.f32((float)u), true;
      if (type == EdgeT_F64 || type == EdgeT_Float) return w.f64((double)u), true;
      w.uint(u);
      return true;
    case 'd':
      memcpy(&d, e.v, 8);
      if (type == EdgeT_F32) return w.f32((float)d), true;
      if (type && type != EdgeT_F64 && type != EdgeT_Float && type != EdgeT_Any) return false;
      w.f64(d);
      return true;
    case 's':
      if (type && type != EdgeT_Str && type != EdgeT_Any) return false;
      w.text((const char*)e.v, e.len);
      return true;
    case 'y':
      if (type && type != EdgeT_Bytes && type != EdgeT_Any) return false;
      w.bytes(e.v, e.len);
      return true;
    case 'r':  // a pre-encoded item: the caller vouches for its type
      w.raw(e.v, e.len);
      return true;
  }
  return false;
}

// 0 written, -1 the value does not fit the field's type, -2 out is too small.
inline int EdgeFieldsBase::writeFixed(uint8_t* out, size_t cap, size_t& len, const Entry& e, uint8_t type) const {
  using namespace edgelite;
  auto putBE = [&](uint64_t v, size_t wdt) {
    if (len + wdt > cap) return -2;
    for (size_t k = 0; k < wdt; ++k) out[len++] = (uint8_t)(v >> (8 * (wdt - 1 - k)));
    return 0;
  };
  int64_t i;
  uint64_t u;
  double d;
  switch (type) {
    case EdgeT_Bool:
      if (e.tag != 'b') return -1;
      return putBE(e.v[0] ? 1 : 0, 1);
    case EdgeT_F32:
    case EdgeT_F64: {
      if (e.tag == 'd')
        memcpy(&d, e.v, 8);
      else if (e.tag == 'i')
        memcpy(&i, e.v, 8), d = (double)i;
      else if (e.tag == 'u')
        memcpy(&u, e.v, 8), d = (double)u;
      else
        return -1;
      if (type == EdgeT_F32) {
        float f = (float)d;
        uint32_t b;
        memcpy(&b, &f, 4);
        return putBE(b, 4);
      }
      uint64_t b;
      memcpy(&b, &d, 8);
      return putBE(b, 8);
    }
    case EdgeT_Str:
    case EdgeT_Bytes:
      if ((type == EdgeT_Str) != (e.tag == 's') || (e.tag != 's' && e.tag != 'y')) return -1;
      if (len + 1 + e.len > cap) return -2;
      out[len++] = (uint8_t)e.len;
      memcpy(out + len, e.v, e.len);
      len += e.len;
      return 0;
    default: {
      size_t wdt = fixedWidth(type);
      if (!wdt) return -1;
      if (e.tag == 'i') {
        memcpy(&i, e.v, 8);
        if (isUnsigned(type) ? (i < 0 || (uint64_t)i > unsignedMax(type)) : (i < signedMin(type) || i > signedMax(type))) return -1;
        return putBE((uint64_t)i, wdt);
      }
      if (e.tag == 'u') {
        memcpy(&u, e.v, 8);
        if (isUnsigned(type) ? u > unsignedMax(type) : u > (uint64_t)signedMax(type)) return -1;
        return putBE(u, wdt);
      }
      return -1;  // 'r' (pre-encoded CBOR) and anything else: not in a fixed value
    }
  }
}

inline int EdgeFieldsBase::write(const EdgeValueSpec* spec, bool mixed, uint8_t* out, size_t cap) const {
  using namespace edgelite;
  if (_over) return -2;  // a value did not fit the buffer: never send part of it
  if (spec && spec->fixed) {
    uint8_t optional = 0;
    for (uint8_t k = 0; k < spec->count; ++k)
      if (!(spec->fields[k].flags & kEdgeFieldRequired)) ++optional;
    size_t len = (optional + 7) / 8;
    if (len > cap) return -2;
    memset(out, 0, len);
    // Every entry must name a field.
    size_t pos = 0;
    Entry e;
    while (entryAt(pos, e))
      if (!fieldOf(spec, e)) return -1;
    uint8_t oi = 0;
    for (uint8_t k = 0; k < spec->count; ++k) {
      const EdgeFieldSpec& f = spec->fields[k];
      const Entry* found = nullptr;
      Entry cur;
      pos = 0;
      while (entryAt(pos, cur))
        if (fieldOf(spec, cur) == &f) found = &cur, pos = _len;  // stop at the first
      bool req = f.flags & kEdgeFieldRequired;
      if (!found) {
        if (req) return -1;
        ++oi;
        continue;
      }
      if (!req) {
        out[oi / 8] |= (uint8_t)(1 << (oi % 8));
        ++oi;
      }
      if (int rc = writeFixed(out, cap, len, *found, f.type)) return rc;
    }
    return (int)len;
  }
  // CBOR map.
  size_t count = 0, pos = 0;
  Entry e;
  while (entryAt(pos, e)) ++count;
  if (count == 0) return 0;
  CborWriter w(out, cap);
  w.map(count);
  pos = 0;
  while (entryAt(pos, e)) {
    const EdgeFieldSpec* f = spec ? fieldOf(spec, e) : nullptr;
    if (spec && f) {
      w.uint(f->n);
      if (!writeCbor(w, e, f->type)) return -1;
    } else if (e.name && (!spec || mixed)) {
      w.text(e.name);
      if (!writeCbor(w, e, 0)) return -1;
    } else {
      return -1;  // a field number without a profile, or an undeclared name in a typed value
    }
  }
  return w.overflow() ? -2 : (int)w.length();
}

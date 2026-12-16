// AgentRuntime Edge - typed values: EdgeArgs and EdgeArray (read), EdgeFields and EdgeList (write).
// SPDX-License-Identifier: MIT
//
// The same classes in both builds (compact protocol spec 6.1). A field is addressed by its number (device profile) or
// its name. EdgeArgs reads a received value in place: JSON in the full build (EdgeJsonValues.h), CBOR and fixed values
// in Lite (lite/EdgeCborValues.h). EdgeFields<N> collects values in N bytes, and the library writes them in the
// encoding the session needs.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "EdgeApi.h"
#include "EdgeFieldTypes.h"
#include "EdgeProfile.h"
#if defined(EDGE_API_FULL)
#include <stdlib.h>

#include <functional>

#include "EdgeConfig.h"
#include "EdgeJsonValues.h"
#else
#include "lite/EdgeCborValues.h"
#include "lite/EdgeLiteConfig.h"
#endif

inline namespace EDGE_API_NS {

class EdgeArray;
class EdgeFieldsBase;

// One received value of any type, to pass on unchanged: result.set("level", args.value("level")).
class EdgeValue {
 public:
  EdgeValue() {}
  explicit EdgeValue(const edgecodec::Value& v) : _v(v) {}
  // The value is there and not null.
  bool has() const { return _v.there(); }

 private:
  friend class EdgeValuesBase;
  edgecodec::Value _v;
};

// Received values: a command's arguments, a desired state, or an object inside one. A getter returns its default when
// the field is missing or has another type.
class EdgeArgs {
 public:
  EdgeArgs() {}
  explicit EdgeArgs(const edgecodec::Map& m) : _m(m) {}  // library use
#if !defined(EDGE_API_FULL)
  EdgeArgs(const uint8_t* p, size_t n, const EdgeValueSpec* spec = nullptr, const EdgeProfileRef* profile = nullptr)
      : _m(p, n, spec, profile) {}
#endif

  // The field is there and not null.
  bool has(uint8_t n) const { return at(n).there(); }
  bool has(const char* name) const { return at(name).there(); }

  bool getBool(uint8_t n, bool def = false) const { return at(n).asBool(def); }
  int64_t getInt(uint8_t n, int64_t def = 0) const { return at(n).asInt(def); }
  uint64_t getUint(uint8_t n, uint64_t def = 0) const { return (uint64_t)at(n).asInt((int64_t)def); }
  double getFloat(uint8_t n, double def = 0) const { return at(n).asFloat(def); }
  EdgeStr getString(uint8_t n) const { return at(n).asStr(); }
  bool getBool(const char* name, bool def = false) const { return at(name).asBool(def); }
  int64_t getInt(const char* name, int64_t def = 0) const { return at(name).asInt(def); }
  uint64_t getUint(const char* name, uint64_t def = 0) const { return (uint64_t)at(name).asInt((int64_t)def); }
  double getFloat(const char* name, double def = 0) const { return at(name).asFloat(def); }
  EdgeStr getString(const char* name) const { return at(name).asStr(); }
  // Bytes are bytes with a profile. A device described in the sketch gets them as base64 text, as JSON carries them.
  EdgeStr getBytes(uint8_t n) const { return at(n).asBytes(); }
  EdgeStr getBytes(const char* name) const { return at(name).asBytes(); }
  // An enum is its value's index with a profile (the generated header has the constants). A device described in the
  // sketch gets the value's text: use getString.
  int getEnum(uint8_t n, int def = -1) const { return (int)at(n).asInt(def); }
  int getEnum(const char* name, int def = -1) const { return (int)at(name).asInt(def); }

  // A nested object or array; empty when the field is missing or is something else.
  EdgeArgs object(uint8_t n) const { return EdgeArgs(at(n).map(_m.profile)); }
  EdgeArgs object(const char* name) const { return EdgeArgs(at(name).map(_m.profile)); }
  inline EdgeArray array(uint8_t n) const;
  inline EdgeArray array(const char* name) const;

  // A field of any type, to pass on.
  EdgeValue value(uint8_t n) const { return EdgeValue(at(n)); }
  EdgeValue value(const char* name) const { return EdgeValue(at(name)); }
  EdgeValue value() const { return EdgeValue(_m.self()); }  // all of them, as one object

 private:
  edgecodec::Value at(uint8_t n) const { return _m.find(n, nullptr); }
  edgecodec::Value at(const char* name) const { return _m.find(0, name); }
  edgecodec::Map _m;
};

// A received array: length() items, read by position with the same getters.
class EdgeArray {
 public:
  EdgeArray() {}
  explicit EdgeArray(const edgecodec::List& l) : _l(l) {}  // library use
  size_t length() const { return _l.length(); }
  bool getBool(size_t i, bool def = false) const { return _l.at(i).asBool(def); }
  int64_t getInt(size_t i, int64_t def = 0) const { return _l.at(i).asInt(def); }
  uint64_t getUint(size_t i, uint64_t def = 0) const { return (uint64_t)_l.at(i).asInt((int64_t)def); }
  double getFloat(size_t i, double def = 0) const { return _l.at(i).asFloat(def); }
  EdgeStr getString(size_t i) const { return _l.at(i).asStr(); }
  EdgeStr getBytes(size_t i) const { return _l.at(i).asBytes(); }
  int getEnum(size_t i, int def = -1) const { return (int)_l.at(i).asInt(def); }
  EdgeArgs object(size_t i) const { return EdgeArgs(_l.at(i).map(_l.profile)); }
  EdgeArray array(size_t i) const { return EdgeArray(_l.at(i).list(_l.profile)); }
  EdgeValue value(size_t i) const { return EdgeValue(_l.at(i)); }
  EdgeValue value() const { return EdgeValue(_l.self()); }  // the whole array

 private:
  edgecodec::List _l;
};

inline EdgeArray EdgeArgs::array(uint8_t n) const { return EdgeArray(at(n).list(_m.profile)); }
inline EdgeArray EdgeArgs::array(const char* name) const { return EdgeArray(at(name).list(_m.profile)); }

// The buffer behind EdgeFields and EdgeList. A value that does not fit is refused as a whole and remembered: values
// that overflowed are never sent in part.
class EdgeValuesBase {
 public:
  EdgeValuesBase(const EdgeValuesBase&) = delete;
  EdgeValuesBase& operator=(const EdgeValuesBase&) = delete;
  void clear() { _len = 0, _over = false, _failed = false; }
  bool empty() const { return _len == 0; }
  bool overflow() const { return _over; }

 protected:
  EdgeValuesBase(uint8_t* buf, size_t cap) : _b(buf), _cap(cap) {}

  // An entry: u8 n, u8 tag (bit 7: a name pointer follows), [const char* name], then b: 1 byte; i, u, d: 8 bytes;
  // s text, y bytes, r a received value as it came (CBOR or JSON text), o an object's entries, a an array's entries: u16 length and the bytes.
  static bool sized(char tag) { return tag != 'b' && tag != 'i' && tag != 'u' && tag != 'd'; }
  bool put(uint8_t n, const char* name, char tag, const void* v, size_t len) {
    if (_failed) return false;
    bool sz = sized(tag);
    size_t need = 2 + (name ? sizeof(const char*) : 0) + (sz ? 2 : 0) + len;
    if (len > 0xFFFF || !room(need)) return (_over = true), false;
    _b[_len++] = n;
    _b[_len++] = (uint8_t)((uint8_t)tag | (name ? 0x80 : 0));
    if (name) memcpy(_b + _len, &name, sizeof(const char*)), _len += sizeof(const char*);
    if (sz) _b[_len++] = (uint8_t)(len >> 8), _b[_len++] = (uint8_t)len;
    if (len) memcpy(_b + _len, v, len);
    _len += len;
    return true;
  }
  bool putInt(uint8_t n, const char* name, long long v) {
    int64_t x = v;
    return put(n, name, 'i', &x, 8);
  }
  bool putUint(uint8_t n, const char* name, unsigned long long v) {
    uint64_t x = v;
    return put(n, name, 'u', &x, 8);
  }
  bool putStr(uint8_t n, const char* name, const char* s) { return put(n, name, 's', s, s ? strlen(s) : 0); }
  // A received value, copied as it came. False when there is none.
#if defined(EDGE_API_FULL)
  bool putValue(uint8_t n, const char* name, const EdgeValue& v);
#else
  bool putValue(uint8_t n, const char* name, const EdgeValue& v) {
    using namespace edgecodec;
    const Value& x = v._v;
    const uint8_t* p;
    size_t len;
    if (!x.found) return false;
    uint8_t major = x.fixed ? 0xFF : x.item.major, type = x.fixed ? x.type : 0;
    if (major == 3 || type == EdgeT_Str) return putChars(n, name, 's', x.asStr());
    if (major == 2 || type == EdgeT_Bytes) return putChars(n, name, 'y', x.asBytes());
    if (type == EdgeT_Bool || (major == 7 && (x.item.info == 20 || x.item.info == 21))) {
      bool b = x.asBool(false);
      return put(n, name, 'b', &b, 1);
    }
    if (isFloat(type) || (major == 7 && x.item.info >= 25)) {
      double d = x.asFloat(0);
      return put(n, name, 'd', &d, 8);
    }
    if (x.fixed || major < 2) {
      int64_t i = x.asInt(0);
      return put(n, name, major == 1 || isSigned(type) ? 'i' : 'u', &i, 8);
    }
    return x.raw(&p, &len) && put(n, name, 'r', p, len);  // an object, an array or null
  }
  bool putChars(uint8_t n, const char* name, char tag, const EdgeStr& s) { return put(n, name, tag, s.p, s.len); }
#endif
  // Another object's or array's values, copied in.
  bool putNested(uint8_t n, const char* name, char tag, const EdgeValuesBase& v) {
    if (v._over) return (_over = true), false;
    return put(n, name, tag, v._b, v._len);
  }
  bool room(size_t need) {
#if defined(EDGE_API_FULL)
    if (_grows && _len + need > _cap) {
      size_t cap = _cap ? _cap : 64;
      while (cap < _len + need) cap *= 2;
      uint8_t* b = cap <= 4 * (size_t)EDGE_MAX_FRAME_BYTES ? (uint8_t*)realloc(_b, cap) : nullptr;
      if (!b) return false;
      _b = b;
      _cap = cap;
    }
#endif
    return _len + need <= _cap;
  }

  struct Entry {
    uint8_t n;
    char tag;
    const char* name;
    const uint8_t* v;
    size_t len;
  };
  static bool entryAt(const uint8_t* b, size_t end, size_t& pos, Entry& e) {
    if (pos >= end) return false;
    e.n = b[pos++];
    uint8_t t = b[pos++];
    e.tag = (char)(t & 0x7F);
    e.name = nullptr;
    if (t & 0x80) memcpy(&e.name, b + pos, sizeof(const char*)), pos += sizeof(const char*);
    if (sized(e.tag)) {
      e.len = (size_t)b[pos] << 8 | b[pos + 1];
      pos += 2;
    } else {
      e.len = e.tag == 'b' ? 1 : 8;
    }
    e.v = b + pos;
    pos += e.len;
    return true;
  }

  uint8_t* _b;
  size_t _cap, _len = 0;
  bool _over = false, _failed = false;
#if defined(EDGE_API_FULL)
  bool _grows = false;
  friend struct EdgeFieldsToJson;
#endif
};

// An array to send: EdgeList<64> l; l.add(1); l.add(2); fields.set("levels", l);
class EdgeListBase : public EdgeValuesBase {
 public:
  bool add(bool v) { return put(0, nullptr, 'b', &v, 1); }
  bool add(int v) { return putInt(0, nullptr, v); }
  bool add(long v) { return putInt(0, nullptr, v); }
  bool add(long long v) { return putInt(0, nullptr, v); }
  bool add(unsigned v) { return putUint(0, nullptr, v); }
  bool add(unsigned long v) { return putUint(0, nullptr, v); }
  bool add(unsigned long long v) { return putUint(0, nullptr, v); }
  bool add(double v) { return put(0, nullptr, 'd', &v, 8); }
  bool add(const char* s) { return putStr(0, nullptr, s); }
  bool add(const EdgeStr& s) { return put(0, nullptr, 's', s.p, s.len); }
  inline bool add(const EdgeFieldsBase& object);
  bool add(const EdgeValue& received) { return putValue(0, nullptr, received); }
  bool add(const EdgeArgs& received) { return add(received.value()); }
  bool add(const EdgeArray& received) { return add(received.value()); }
  bool add(const EdgeListBase& array) { return putNested(0, nullptr, 'a', array); }
  bool addBytes(const uint8_t* p, size_t len) { return put(0, nullptr, 'y', p, len); }
  bool addEnum(uint8_t index) { return putUint(0, nullptr, index); }

 protected:
  EdgeListBase(uint8_t* buf, size_t cap) : EdgeValuesBase(buf, cap) {}
};

// Values to send: a command's result, an event's payload, a state, or an object inside one. Setting a field again
// replaces its value. Names are kept as pointers until the values are sent: use string literals. Values are copied.
class EdgeFieldsBase : public EdgeValuesBase {
 public:
  bool set(uint8_t n, bool v) { return once(n, nullptr), put(n, nullptr, 'b', &v, 1); }
  bool set(uint8_t n, int v) { return once(n, nullptr), putInt(n, nullptr, v); }
  bool set(uint8_t n, long v) { return once(n, nullptr), putInt(n, nullptr, v); }
  bool set(uint8_t n, long long v) { return once(n, nullptr), putInt(n, nullptr, v); }
  bool set(uint8_t n, unsigned v) { return once(n, nullptr), putUint(n, nullptr, v); }
  bool set(uint8_t n, unsigned long v) { return once(n, nullptr), putUint(n, nullptr, v); }
  bool set(uint8_t n, unsigned long long v) { return once(n, nullptr), putUint(n, nullptr, v); }
  bool set(uint8_t n, double v) { return once(n, nullptr), put(n, nullptr, 'd', &v, 8); }
  bool set(uint8_t n, const char* s) { return once(n, nullptr), putStr(n, nullptr, s); }
  bool set(uint8_t n, const EdgeStr& s) { return once(n, nullptr), put(n, nullptr, 's', s.p, s.len); }
  bool set(uint8_t n, const EdgeFieldsBase& object) { return once(n, nullptr), putNested(n, nullptr, 'o', object); }
  bool set(uint8_t n, const EdgeListBase& array) { return once(n, nullptr), putNested(n, nullptr, 'a', array); }
  bool set(uint8_t n, const EdgeValue& received) { return once(n, nullptr), putValue(n, nullptr, received); }
  bool set(uint8_t n, const EdgeArgs& received) { return set(n, received.value()); }
  bool set(uint8_t n, const EdgeArray& received) { return set(n, received.value()); }
  bool setBytes(uint8_t n, const uint8_t* p, size_t len) { return once(n, nullptr), put(n, nullptr, 'y', p, len); }
  bool setEnum(uint8_t n, uint8_t index) { return once(n, nullptr), putUint(n, nullptr, index); }

  bool set(const char* name, bool v) { return once(0, name), put(0, name, 'b', &v, 1); }
  bool set(const char* name, int v) { return once(0, name), putInt(0, name, v); }
  bool set(const char* name, long v) { return once(0, name), putInt(0, name, v); }
  bool set(const char* name, long long v) { return once(0, name), putInt(0, name, v); }
  bool set(const char* name, unsigned v) { return once(0, name), putUint(0, name, v); }
  bool set(const char* name, unsigned long v) { return once(0, name), putUint(0, name, v); }
  bool set(const char* name, unsigned long long v) { return once(0, name), putUint(0, name, v); }
  bool set(const char* name, double v) { return once(0, name), put(0, name, 'd', &v, 8); }
  bool set(const char* name, const char* s) { return once(0, name), putStr(0, name, s); }
  bool set(const char* name, const EdgeStr& s) { return once(0, name), put(0, name, 's', s.p, s.len); }
  bool set(const char* name, const EdgeFieldsBase& object) { return once(0, name), putNested(0, name, 'o', object); }
  bool set(const char* name, const EdgeListBase& array) { return once(0, name), putNested(0, name, 'a', array); }
  bool set(const char* name, const EdgeValue& received) { return once(0, name), putValue(0, name, received); }
  bool set(const char* name, const EdgeArgs& received) { return set(name, received.value()); }
  bool set(const char* name, const EdgeArray& received) { return set(name, received.value()); }
  bool setBytes(const char* name, const uint8_t* p, size_t len) { return once(0, name), put(0, name, 'y', p, len); }
  bool setEnum(const char* name, uint8_t index) { return once(0, name), putUint(0, name, index); }
  // The command failed, and why (a short text or code of up to 64 bytes, copied). The values set so far are dropped.
  void fail(const char* message) {
    size_t n = message ? strlen(message) : 0;
    if (n == 0) message = "failed", n = 6;
    if (n > 64) n = 64;
    clear();
    if (!room(n + 1)) {
      if (!_cap) return;
      n = _cap - 1;
    }
    memcpy(_b, message, n);
    _b[n] = 0;
    _failed = true;
  }
  const char* failure() const { return _failed ? (const char*)_b : nullptr; }

#if !defined(EDGE_API_FULL)
  // Library use: writes the values for spec (null: a device described in the sketch, text keys). mixed: names the
  // spec does not have become text keys (results). Returns the length; -1 when a value does not fit its field; -2 when
  // the values do not fit: out is too small, or a set() did not fit this buffer (overflow()).
  int write(const EdgeValueSpec* spec, const EdgeProfileRef* profile, bool mixed, uint8_t* out, size_t cap) const;
#endif

 protected:
  EdgeFieldsBase(uint8_t* buf, size_t cap) : EdgeValuesBase(buf, cap) {}

 private:
  friend struct EdgeFieldsToJson;  // the full build's writer
  // Removes the field's earlier value, so the last set() wins.
  void once(uint8_t n, const char* name) {
    size_t pos = 0, start = 0;
    Entry e;
    if (_failed) return;
    while (entryAt(_b, _len, pos, e)) {
      if (name ? e.name && strcmp(e.name, name) == 0 : !e.name && e.n == n) {
        memmove(_b + start, _b + pos, _len - pos);
        _len -= pos - start;
        return;
      }
      start = pos;
    }
  }

  // How a map's keys are written: by the spec (SpecOrName: names it does not have stay names), as numbers only (an
  // object whose fields the profile header does not list), or as names only (no profile, or a field of type any).
  enum class Keys : uint8_t { Spec, SpecOrName, Number, Name };
  static bool inRange(const Entry& e, const EdgeFieldSpec* f, const EdgeProfileRef* profile);
  static const EdgeFieldSpec* fieldOf(const EdgeValueSpec* spec, const Entry& e) {
    return e.name ? edgecodec::fieldByName(spec, e.name, strlen(e.name)) : edgecodec::fieldByNumber(spec, e.n);
  }
#if !defined(EDGE_API_FULL)
  static bool writeMap(edgecodec::CborWriter& w, const uint8_t* b, size_t len, const EdgeValueSpec* spec, Keys keys,
                       const EdgeProfileRef* profile);
  static bool writeItem(edgecodec::CborWriter& w, const Entry& e, const EdgeFieldSpec* f, const EdgeProfileRef* profile);
  static int writeFixed(edgecodec::CborWriter& w, const Entry& e, const EdgeFieldSpec& f, const EdgeProfileRef* profile);
#endif
};

inline bool EdgeListBase::add(const EdgeFieldsBase& object) { return putNested(0, nullptr, 'o', object); }

// N: the room in bytes. A number takes 10, true or false 3, text and bytes 4 plus their length; a value set by name 4 more.
template <size_t N>
class EdgeFields : public EdgeFieldsBase {
  static_assert(N >= 16, "EdgeFields<N>: N is the room in bytes, at least 16 (a number set by name takes 14).");

 public:
  EdgeFields() : EdgeFieldsBase(_buf, N) {}

 private:
  uint8_t _buf[N];
};
template <size_t N>
class EdgeList : public EdgeListBase {
 public:
  EdgeList() : EdgeListBase(_buf, N) {}

 private:
  uint8_t _buf[N];
};

// The result a command handler fills.
#if defined(EDGE_API_FULL)
// Grows as needed; what does not fit a frame is answered as result_truncated.
class EdgeResult : public EdgeFieldsBase {
 public:
  EdgeResult() : EdgeFieldsBase(nullptr, 0) { _grows = true; }
  ~EdgeResult() { free(_b); }
};
#else
// EDGE_LITE_RESULT_BYTES of values (96 by default); a larger result is answered as result_truncated.
typedef EdgeFields<EDGE_LITE_RESULT_BYTES> EdgeResult;
#endif

// --- writing the values ---

// The entry's value fits the field's type.
inline bool EdgeFieldsBase::inRange(const Entry& e, const EdgeFieldSpec* f, const EdgeProfileRef* profile) {
  using namespace edgecodec;
  uint8_t type = f ? f->type : 0;
  uint32_t types = kFloatTypes;  // d
  switch (e.tag) {
    case 'r': return true;  // the caller vouches for its type
    case 'b': types = 1u << EdgeT_Bool; break;
    case 's': types = 1u << EdgeT_Str; break;
    case 'y': types = 1u << EdgeT_Bytes; break;
    case 'o': types = 1u << EdgeT_Object; break;
    case 'a': types = 1u << EdgeT_Array; break;
    case 'i':
    case 'u': types = kSignedTypes | kUnsignedTypes | kFloatTypes; break;
  }
  if (!((types | kAnyTypes) >> type & 1)) return false;
  if ((e.tag != 'i' && e.tag != 'u') || !((kSignedTypes | kUnsignedTypes) >> type & 1)) return true;
  uint64_t u;
  memcpy(&u, e.v, 8);
  if (!fitsInt(type, u, e.tag == 'i' && (int64_t)u < 0)) return false;
  const EdgeFieldDetail* d = type == EdgeT_Enum ? detailOf(profile, f) : nullptr;
  return !d || u < d->valueCount;
}

#if !defined(EDGE_API_FULL)  // the full build writes JSON: EdgeJsonValues.cpp

inline bool EdgeFieldsBase::writeItem(edgecodec::CborWriter& w, const Entry& e, const EdgeFieldSpec* f,
                                      const EdgeProfileRef* profile) {
  using namespace edgecodec;
  if (!inRange(e, f, profile)) return false;
  uint8_t type = f ? f->type : 0;
  int64_t i;
  double d;
  switch (e.tag) {
    case 'b':
      w.boolean(e.v[0] != 0);
      return true;
    case 'i':
    case 'u':
      memcpy(&i, e.v, 8);
      if (isFloat(type)) {
        d = e.tag == 'i' ? (double)i : (double)(uint64_t)i;
        break;
      }
      if (e.tag == 'i') w.sint(i);
      else w.uint((uint64_t)i);
      return true;
    case 'd':
      memcpy(&d, e.v, 8);
      break;
    case 's':
      w.text((const char*)e.v, e.len);
      return true;
    case 'y':
      w.bytes(e.v, e.len);
      return true;
    case 'r':
      w.raw(e.v, e.len);
      return true;
    case 'o': {
      const EdgeFieldDetail* t = detailOf(profile, f);
      return writeMap(w, e.v, e.len, t ? &t->fields : nullptr,
                      t ? Keys::Spec : type == EdgeT_Object ? Keys::Number : Keys::Name, profile);
    }
    default: {  // 'a'
      const EdgeFieldDetail* t = detailOf(profile, f);
      size_t count = 0, pos = 0;
      Entry x;
      while (entryAt(e.v, e.len, pos, x)) ++count;
      w.array(count);
      pos = 0;
      while (entryAt(e.v, e.len, pos, x))
        if (!writeItem(w, x, t ? t->item : nullptr, profile)) return false;
      return true;
    }
  }
  if (type == EdgeT_F32) w.f32((float)d);
  else w.f64(d);
  return true;
}

inline bool EdgeFieldsBase::writeMap(edgecodec::CborWriter& w, const uint8_t* b, size_t len, const EdgeValueSpec* spec,
                                     Keys keys, const EdgeProfileRef* profile) {
  size_t count = 0, pos = 0;
  Entry e;
  while (entryAt(b, len, pos, e)) ++count;
  w.map(count);
  pos = 0;
  while (entryAt(b, len, pos, e)) {
    const EdgeFieldSpec* f = fieldOf(spec, e);
    if (f) {
      w.uint(f->n);
    } else if (e.name && (keys == Keys::Name || keys == Keys::SpecOrName)) {
      w.text(e.name);
    } else if (!e.name && keys == Keys::Number) {
      w.uint(e.n);
    } else {
      return false;  // a field number without a profile, or a name the typed value does not have
    }
    if (!writeItem(w, e, f, profile)) return false;
  }
  return true;
}

// 0 written, -1 the value does not fit the field's type, -2 it is too long for a fixed value.
inline int EdgeFieldsBase::writeFixed(edgecodec::CborWriter& w, const Entry& e, const EdgeFieldSpec& f,
                                      const EdgeProfileRef* profile) {
  using namespace edgecodec;
  if (e.tag == 'r' || !inRange(e, &f, profile)) return -1;
  if (e.tag == 's' || e.tag == 'y') {
    if (e.len > 255) return -2;
    w.be(e.len, 1);
    w.raw(e.v, e.len);
    return 0;
  }
  uint64_t u = 0;
  if (e.tag == 'b') {
    u = e.v[0] ? 1 : 0;
  } else {
    memcpy(&u, e.v, 8);
    if (isFloat(f.type)) {
      double d;
      if (e.tag == 'd') memcpy(&d, e.v, 8);
      else d = e.tag == 'i' ? (double)(int64_t)u : (double)u;
      if (f.type == EdgeT_F32) {
        float s = (float)d;
        uint32_t b;
        memcpy(&b, &s, 4);
        u = b;
      } else {
        memcpy(&u, &d, 8);
      }
    }
  }
  w.be(u, fixedWidth(f.type));
  return 0;
}

inline int EdgeFieldsBase::write(const EdgeValueSpec* spec, const EdgeProfileRef* profile, bool mixed, uint8_t* out,
                                 size_t cap) const {
  using namespace edgecodec;
  if (_over) return -2;  // a value did not fit the buffer: never send part of it
  size_t len = _failed ? 0 : _len, pos = 0;
  Entry e;
  CborWriter w(out, cap);
  if (spec && spec->fixed) {
    // Every entry must name a field, and every required field must be there.
    while (entryAt(_b, len, pos, e))
      if (!fieldOf(spec, e)) return -1;
    uint8_t optional = 0, oi = 0;
    for (uint8_t k = 0; k < spec->count; ++k)
      if (!(spec->fields[k].flags & kEdgeFieldRequired)) ++optional;
    size_t bits = (optional + 7) / 8;
    if (bits > cap) return -2;
    while (bits--) w.be(0, 1);
    for (uint8_t k = 0; k < spec->count; ++k) {
      const EdgeFieldSpec& f = spec->fields[k];
      bool req = f.flags & kEdgeFieldRequired, found = false;
      pos = 0;
      while (!found && entryAt(_b, len, pos, e)) found = fieldOf(spec, e) == &f;
      if (!found && req) return -1;
      if (found) {
        if (!req) out[oi / 8] |= (uint8_t)(1 << (oi % 8));
        if (int rc = writeFixed(w, e, f, profile)) return rc;
      }
      if (!req) ++oi;
    }
    return w.overflow() ? -2 : (int)w.length();
  }
  if (len == 0) return 0;
  if (!writeMap(w, _b, len, spec, !spec ? Keys::Name : mixed ? Keys::SpecOrName : Keys::Spec, profile)) return -1;
  return w.overflow() ? -2 : (int)w.length();
}

#endif  // !EDGE_API_FULL

// A command or desired-state handler: read args, do the work, fill result, return true. To fail: result.fail("why");
// return false. The second form gets a pointer of yours first (an object, a pin number).
#if defined(EDGE_API_FULL)
typedef std::function<bool(const EdgeArgs& args, EdgeResult& result)> EdgeHandler;
#else
typedef bool (*EdgeHandler)(const EdgeArgs& args, EdgeResult& result);
#endif
typedef bool (*EdgeCtxHandler)(void* ctx, const EdgeArgs& args, EdgeResult& result);

}  // inline namespace EDGE_API_NS

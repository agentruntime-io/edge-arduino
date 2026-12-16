// AgentRuntime Edge - JSON to typed values and back (full build).
// SPDX-License-Identifier: MIT
#include "EdgeConfig.h"
#if EDGE_WITH_JSON
#include "EdgeClient.h"
#include "EdgeJsonValues.h"

using namespace edgecodec;

namespace {

const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64(const uint8_t* p, size_t n) {
  std::string s;
  s.reserve((n + 2) / 3 * 4);
  for (size_t i = 0; i < n; i += 3) {
    uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
    s += kB64[v >> 18];
    s += kB64[(v >> 12) & 63];
    s += i + 1 < n ? kB64[(v >> 6) & 63] : '=';
    s += i + 2 < n ? kB64[v & 63] : '=';
  }
  return s;
}

bool unbase64(const char* p, size_t n, std::string& out) {
  if (n % 4) return false;
  while (n && p[n - 1] == '=') --n;
  uint32_t v = 0;
  int bits = 0;
  for (size_t i = 0; i < n; ++i) {
    const char* at = p[i] ? strchr(kB64, p[i]) : nullptr;
    if (!at) return false;
    v = v << 6 | (uint32_t)(at - kB64);
    bits += 6;
    if (bits >= 8) bits -= 8, out += (char)(v >> bits);
  }
  return true;
}

// A whole number (3 or 3.0) as the bits of an int64 or uint64; neg says which.
bool wholeNumber(JsonVariantConst v, uint64_t& u, bool& neg) {
  neg = false;
  if (v.is<unsigned long long>()) return u = v.as<unsigned long long>(), true;
  if (v.is<long long>()) return u = (uint64_t)v.as<long long>(), neg = true;
  if (!v.is<double>()) return false;
  double d = v.as<double>();
  if (d < -9.2e18 || d > 9.2e18 || d != (double)(long long)d) return false;
  u = (uint64_t)(long long)d;
  neg = d < 0;
  return true;
}

// The index of an enum's value in the profile, or -1.
int enumIndex(JsonVariantConst v, const EdgeFieldDetail* d) {
  JsonString s = v.as<JsonString>();
  if (s.isNull() || !d) return -1;
  for (uint8_t i = 0; i < d->valueCount; ++i)
    if (strlen(d->values[i]) == s.size() && !memcmp(d->values[i], s.c_str(), s.size())) return i;
  return -1;
}

void setText(JsonVariant out, const void* p, size_t n) { out.set(JsonString((const char*)p, n)); }
}  // namespace

// Writes what a sketch set (the entries of EdgeFields) as JSON, with the rules of the Lite build's
// EdgeFieldsBase::write.
inline namespace EDGE_API_NS {
struct EdgeFieldsToJson {
  typedef EdgeFieldsBase::Entry Entry;
  typedef EdgeFieldsBase::Keys Keys;
  enum class Wrote : uint8_t { No, Yes, NotYet };
  static bool object(JsonObject out, const uint8_t* b, size_t len, const EdgeValueSpec* spec, Keys keys,
                     const EdgeProfileRef* profile);
  static bool value(JsonVariant out, const Entry& e, const EdgeFieldSpec* f, const EdgeProfileRef* profile);
  static Wrote typed(JsonVariant out, const Entry& e, const EdgeFieldSpec* f, const EdgeProfileRef* profile);
  static int fixed(const EdgeFieldsBase& in, const EdgeValueSpec* spec);
  static int write(const EdgeFieldsBase& in, const EdgeValueSpec* spec, const EdgeProfileRef* profile, bool mixed,
                   JsonObject out);
};
}  // inline namespace EDGE_API_NS

// What only a device with a profile needs. useProfile() sets g_profile (enableProfileValues), so a sketch that describes
// its device itself links none of it.
struct EdgeProfileValues {
  bool (*fit)(JsonVariantConst v, const EdgeValueSpec* spec, const EdgeProfileRef* profile);
  const EdgeFieldSpec* (*byName)(const EdgeValueSpec* spec, const char* name, size_t len);
  int (*enumIndex)(JsonVariantConst v, const EdgeFieldDetail* d);
  EdgeFieldsToJson::Wrote (*typed)(JsonVariant out, const EdgeFieldsToJson::Entry& e, const EdgeFieldSpec* f,
                                   const EdgeProfileRef* profile);
  int (*fixed)(const EdgeFieldsBase& in, const EdgeValueSpec* spec);
};
static const EdgeProfileValues* g_profile = nullptr;

namespace edgecodec {
inline namespace EDGE_API_NS {

bool Value::asBool(bool def) const { return v.is<bool>() ? v.as<bool>() : def; }
int64_t Value::asInt(int64_t def) const {
  if (spec && spec->type == EdgeT_Enum) {
    int i = g_profile ? g_profile->enumIndex(v, detailOf(profile, spec)) : -1;
    return i < 0 ? def : i;
  }
  if (!v.is<double>()) return def;  // not a number
  return v.is<unsigned long long>() ? (int64_t)v.as<unsigned long long>() : v.as<long long>();
}
double Value::asFloat(double def) const { return v.is<double>() ? v.as<double>() : def; }
EdgeStr Value::asStr() const {
  EdgeStr s;
  if (spec && (spec->type == EdgeT_Enum || spec->type == EdgeT_Bytes)) return s;
  JsonString j = v.as<JsonString>();
  if (!j.isNull()) s.p = j.c_str(), s.len = j.size();
  return s;
}
EdgeStr Value::asBytes() const {
  if (!spec || spec->type != EdgeT_Bytes) return asStr();
  EdgeStr s;
  JsonString j = v.as<JsonString>();
  if (j.isNull() || !bytes) return s;
  bytes->emplace_front();
  std::string& b = bytes->front();
  if (unbase64(j.c_str(), j.size(), b)) s.p = b.data(), s.len = b.size();
  return s;
}
Map Value::map(const EdgeProfileRef*) const {
  const EdgeFieldDetail* d = detailOf(profile, spec);
  return v.is<JsonObjectConst>() ? Map(v, d ? &d->fields : nullptr, profile, bytes, d != nullptr) : Map();
}
List Value::list(const EdgeProfileRef*) const {
  List l;
  if (!v.is<JsonArrayConst>()) return l;
  const EdgeFieldDetail* d = detailOf(profile, spec);
  l.v = v, l.item = d ? d->item : nullptr, l.profile = profile, l.bytes = bytes;
  return l;
}
Value Map::find(uint8_t number, const char* name) const {
  if (nested && name) return Value();
  const EdgeFieldSpec* f = !spec || !g_profile ? nullptr
                           : name              ? g_profile->byName(spec, name, strlen(name))
                                               : fieldByNumber(spec, number);
  if (!name && !f) return Value();
  return Value(v.as<JsonObjectConst>()[f ? f->name : name], f, profile, bytes);
}

}  // inline namespace EDGE_API_NS
}  // namespace edgecodec

inline namespace EDGE_API_NS {

bool EdgeValuesBase::putValue(uint8_t n, const char* name, const EdgeValue& v) {
  const Value& x = v._v;
  if (x.v.isUnbound()) return false;
  uint8_t type = x.spec ? x.spec->type : 0;
  if (type == EdgeT_Enum) return putUint(n, name, (unsigned long long)x.asInt(255));
  if (x.v.is<bool>()) {
    bool b = x.v.as<bool>();
    return put(n, name, 'b', &b, 1);
  }
  if (x.v.is<unsigned long long>()) return putUint(n, name, x.v.as<unsigned long long>());
  if (x.v.is<long long>()) return putInt(n, name, x.v.as<long long>());
  if (x.v.is<double>()) {
    double d = x.v.as<double>();
    return put(n, name, 'd', &d, 8);
  }
  if (x.v.is<const char*>()) {
    EdgeStr t = type == EdgeT_Bytes ? x.asBytes() : x.asStr();
    return put(n, name, type == EdgeT_Bytes ? 'y' : 's', t.p, t.len);
  }
  std::string s;  // an object, an array or null
  serializeJson(x.v, s);
  return put(n, name, 'r', s.data(), s.size());
}

bool EdgeFieldsToJson::object(JsonObject out, const uint8_t* b, size_t len, const EdgeValueSpec* spec, Keys keys,
                              const EdgeProfileRef* profile) {
  size_t pos = 0;
  Entry e;
  while (EdgeFieldsBase::entryAt(b, len, pos, e)) {
    const EdgeFieldSpec* f = !spec ? nullptr : e.name ? g_profile->byName(spec, e.name, strlen(e.name)) : fieldByNumber(spec, e.n);
    // Refused: a field number without a profile, or a name the typed value does not have.
    if (!f && (!e.name || (keys != Keys::Name && keys != Keys::SpecOrName))) return false;
    if (e.name && keys == Keys::Number) return false;  // an object inside a profile's value: by number, as in Lite
    if (!value(out[JsonString(f ? f->name : e.name)].to<JsonVariant>(), e, f, profile)) return false;
  }
  return true;
}
bool EdgeFieldsToJson::value(JsonVariant out, const Entry& e, const EdgeFieldSpec* f, const EdgeProfileRef* profile) {
  if (f) {
    Wrote w = g_profile->typed(out, e, f, profile);
    if (w != Wrote::NotYet) return w == Wrote::Yes;
  }
  const EdgeFieldDetail* d = detailOf(profile, f);
  uint64_t u = 0;
  double x;
  switch (e.tag) {
    case 'b':
      out.set(e.v[0] != 0);
      return true;
    case 'i':
      memcpy(&u, e.v, 8);
      out.set((long long)u);
      return true;
    case 'u':
      memcpy(&u, e.v, 8);
      out.set((unsigned long long)u);
      return true;
    case 'd':
      memcpy(&x, e.v, 8);
      out.set(x);
      return true;
    case 's':
      setText(out, e.v, e.len);
      return true;
    case 'y': {
      std::string t = base64(e.v, e.len);
      setText(out, t.data(), t.size());
      return true;
    }
    case 'r':
      out.set(serialized((const char*)e.v, e.len));
      return true;
    case 'o':
      return object(out.to<JsonObject>(), e.v, e.len, d ? &d->fields : nullptr, d ? Keys::Number : Keys::Name, profile);
    default: {  // 'a'
      JsonArray a = out.to<JsonArray>();
      size_t pos = 0;
      Entry i;
      while (EdgeFieldsBase::entryAt(e.v, e.len, pos, i))
        if (!value(a.add<JsonVariant>(), i, d ? d->item : nullptr, profile)) return false;
      return true;
    }
  }
}
// A field of the profile: its type and range, an enum by its text, and numbers in float fields.
EdgeFieldsToJson::Wrote EdgeFieldsToJson::typed(JsonVariant out, const Entry& e, const EdgeFieldSpec* f,
                                                const EdgeProfileRef* profile) {
  if (!EdgeFieldsBase::inRange(e, f)) return Wrote::No;
  if (e.tag != 'i' && e.tag != 'u' && e.tag != 'd') return Wrote::NotYet;
  uint64_t u;
  memcpy(&u, e.v, 8);
  if (f->type == EdgeT_Enum) {
    const EdgeFieldDetail* d = detailOf(profile, f);
    if (!d || u >= d->valueCount) return Wrote::No;
    setText(out, d->values[u], strlen(d->values[u]));
    return Wrote::Yes;
  }
  if (!isFloat(f->type)) return Wrote::NotYet;
  double x;
  if (e.tag == 'd') memcpy(&x, e.v, 8);
  else x = e.tag == 'i' ? (double)(int64_t)u : (double)u;
  if (f->type == EdgeT_F32) out.set((float)x);
  else out.set(x);
  return Wrote::Yes;
}
// The compact protocol's fixed values: every required field must be there, no objects, and text of up to 255 bytes.
int EdgeFieldsToJson::fixed(const EdgeFieldsBase& in, const EdgeValueSpec* spec) {
  for (uint8_t k = 0; k < spec->count; ++k) {
    const EdgeFieldSpec& f = spec->fields[k];
    bool found = false;
    size_t pos = 0;
    Entry e;
    while (!found && EdgeFieldsBase::entryAt(in._b, in._failed ? 0 : in._len, pos, e)) found = EdgeFieldsBase::fieldOf(spec, e) == &f;
    if (found ? e.tag == 'r' : f.flags & kEdgeFieldRequired) return -1;
    if (found && (e.tag == 's' || e.tag == 'y') && e.len > 255) return -2;
  }
  return 0;
}
int EdgeFieldsToJson::write(const EdgeFieldsBase& in, const EdgeValueSpec* spec, const EdgeProfileRef* profile, bool mixed,
                            JsonObject out) {
  if (in._over) return -2;  // a value did not fit the buffer: never send part of it
  if (spec && spec->fixed) {
    if (int rc = g_profile->fixed(in, spec)) return rc;
    mixed = false;
  }
  return object(out, in._b, in._failed ? 0 : in._len, spec, !spec ? Keys::Name : mixed ? Keys::SpecOrName : Keys::Spec, profile) ? 0 : -1;
}

}  // inline namespace EDGE_API_NS

namespace EdgeProtocol {
namespace {

bool detailed(const EdgeValueSpec& s, const EdgeProfileRef& p);
bool detailed(const EdgeFieldSpec* f, const EdgeProfileRef& p) {
  if (!f || (f->type != EdgeT_Enum && f->type != EdgeT_Object && f->type != EdgeT_Array)) return true;
  const EdgeFieldDetail* d = detailOf(&p, f);
  if (!d) return false;
  return f->type == EdgeT_Object ? detailed(d->fields, p) : f->type == EdgeT_Array ? detailed(d->item, p) : true;
}
bool detailed(const EdgeValueSpec& s, const EdgeProfileRef& p) {
  for (uint8_t i = 0; i < s.count; ++i)
    if (!detailed(&s.fields[i], p)) return false;
  return true;
}

bool fitObject(JsonVariantConst in, const EdgeValueSpec* spec, const EdgeProfileRef* profile);
bool fits(JsonVariantConst v, const EdgeFieldSpec* f, const EdgeProfileRef* profile) {
  uint8_t type = f ? f->type : (uint8_t)EdgeT_Any;
  if (type == EdgeT_Any) return true;
  const EdgeFieldDetail* d = detailOf(profile, f);
  if (type == EdgeT_Enum) return enumIndex(v, d) >= 0;
  if (isSigned(type) || isUnsigned(type)) {
    uint64_t u;
    bool neg;
    return wholeNumber(v, u, neg) && fitsInt(type, u, neg);
  }
  if (isFloat(type)) return v.is<double>();
  if (type == EdgeT_Bool) return v.is<bool>();
  if (type == EdgeT_Object) return v.is<JsonObjectConst>() && fitObject(v, d ? &d->fields : nullptr, profile);
  if (type == EdgeT_Array) {
    if (!v.is<JsonArrayConst>()) return false;
    for (JsonVariantConst e : v.as<JsonArrayConst>())
      if (!fits(e, d ? d->item : nullptr, profile)) return false;
    return true;
  }
  if (!v.is<const char*>()) return false;
  std::string b;
  JsonString s = v.as<JsonString>();
  return type != EdgeT_Bytes || unbase64(s.c_str(), s.size(), b);
}

bool fitObject(JsonVariantConst in, const EdgeValueSpec* spec, const EdgeProfileRef* profile) {
  if (!spec) return true;
  for (JsonPairConst kv : in.as<JsonObjectConst>()) {
    // null is a field left out.
    if (!kv.value().isNull() && !fits(kv.value(), fieldByName(spec, kv.key().c_str(), kv.key().size()), profile)) return false;
  }
  return true;
}

const EdgeProfileValues kProfileValues = {fitObject, fieldByName, enumIndex, EdgeFieldsToJson::typed, EdgeFieldsToJson::fixed};

}  // namespace

bool valuesFit(JsonVariantConst in, const EdgeValueSpec* spec, const EdgeProfileRef* profile) {
  return !spec || g_profile->fit(in, spec, profile);
}

int valuesToJson(const EdgeFieldsBase& in, const EdgeValueSpec* spec, const EdgeProfileRef* profile, bool mixed, JsonDocument& out) {
  int rc = EdgeFieldsToJson::write(in, spec, profile, mixed, out.to<JsonObject>());
  if (rc) return rc;
  return out.overflowed() ? -2 : 0;
}

bool enableProfileValues(const EdgeProfileRef& p) {
  g_profile = &kProfileValues;
  for (uint8_t i = 0; i < p.resourceCount; ++i) {
    const EdgeResourceSpec& r = p.resources[i];
    if (!detailed(r.state, p)) return false;
    for (uint8_t k = 0; k < r.commandCount; ++k)
      if (!detailed(r.commands[k].args, p) || !detailed(r.commands[k].result, p)) return false;
    for (uint8_t k = 0; k < r.eventCount; ++k)
      if (!detailed(r.events[k].fields, p)) return false;
  }
  return true;
}

}  // namespace EdgeProtocol
#endif  // EDGE_WITH_JSON

// JSON to and from the compact protocol's CBOR values, as the relay converts them (wire_json.h). Test code only: the
// library's full build never reads or writes CBOR.
#include "edge/EdgeClient.h"
#include "edge/lite/EdgeCbor.h"
#include "wire_json.h"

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

bool putJson(CborWriter& w, JsonVariantConst v, const EdgeFieldSpec* f, const EdgeProfileRef* profile);

bool putObject(CborWriter& w, JsonObjectConst o, const EdgeValueSpec* spec, const EdgeProfileRef* profile) {
  // null in a typed value is a field left out.
  size_t count = 0;
  for (JsonPairConst kv : o)
    if (!spec || !kv.value().isNull()) ++count;
  w.map(count);
  for (JsonPairConst kv : o) {
    if (spec && kv.value().isNull()) continue;
    const EdgeFieldSpec* f = fieldByName(spec, kv.key().c_str(), kv.key().size());
    if (f) w.uint(f->n);
    else w.text(kv.key().c_str(), kv.key().size());
    if (!putJson(w, kv.value(), f, profile)) return false;
  }
  return true;
}

bool putJson(CborWriter& w, JsonVariantConst v, const EdgeFieldSpec* f, const EdgeProfileRef* profile) {
  uint8_t type = f ? f->type : (uint8_t)EdgeT_Any;
  uint64_t u;
  bool neg;
  const EdgeFieldDetail* d = detailOf(profile, f);
  if (type == EdgeT_Enum) {
    JsonString s = v.as<JsonString>();
    if (s.isNull() || !d) return false;
    for (uint8_t i = 0; i < d->valueCount; ++i)
      if (strlen(d->values[i]) == s.size() && !memcmp(d->values[i], s.c_str(), s.size())) return w.uint(i), true;
    return false;
  }
  if (isSigned(type) || isUnsigned(type)) {
    if (!wholeNumber(v, u, neg)) return false;
    if (!fitsInt(type, u, neg)) return false;
    if (neg) w.sint((int64_t)u);
    else w.uint(u);
    return true;
  }
  if (isFloat(type)) {
    if (!v.is<double>()) return false;
    if (type == EdgeT_F32) w.f32((float)v.as<double>());
    else w.f64(v.as<double>());
    return true;
  }
  bool any = type == EdgeT_Any;
  if (v.is<bool>()) {
    if (!any && type != EdgeT_Bool) return false;
    w.boolean(v.as<bool>());
    return true;
  }
  if (v.is<const char*>()) {
    JsonString s = v.as<JsonString>();
    if (type == EdgeT_Bytes) {
      std::string b;
      if (!unbase64(s.c_str(), s.size(), b)) return false;
      w.bytes((const uint8_t*)b.data(), b.size());
      return true;
    }
    if (!any && type != EdgeT_Str) return false;
    w.text(s.c_str(), s.size());
    return true;
  }
  if (v.is<JsonObjectConst>()) {
    if (!any && type != EdgeT_Object) return false;
    return putObject(w, v.as<JsonObjectConst>(), d ? &d->fields : nullptr, profile);
  }
  if (v.is<JsonArrayConst>()) {
    if (!any && type != EdgeT_Array) return false;
    JsonArrayConst a = v.as<JsonArrayConst>();
    w.array(a.size());
    for (JsonVariantConst e : a)
      if (!putJson(w, e, d ? d->item : nullptr, profile)) return false;
    return true;
  }
  if (!any) return false;
  if (v.isNull()) w.null();
  else if (v.is<unsigned long long>()) w.uint(v.as<unsigned long long>());
  else if (v.is<long long>()) w.sint(v.as<long long>());
  else w.f64(v.as<double>());
  return true;
}

void setText(JsonVariant out, const void* p, size_t n) { out.set(JsonString((const char*)p, n)); }
void setBytes(JsonVariant out, const uint8_t* p, size_t n) {
  std::string s = base64(p, n);
  setText(out, s.data(), s.size());
}
// An integer, or an enum's value by its name.
bool setInt(JsonVariant out, uint64_t u, bool neg, const EdgeFieldSpec* f, const EdgeFieldDetail* d) {
  if (f && f->type == EdgeT_Enum) {
    if (!d || u >= d->valueCount) return false;
    setText(out, d->values[u], strlen(d->values[u]));
  } else if (neg) {
    out.set((long long)u);
  } else {
    out.set((unsigned long long)u);
  }
  return true;
}
void setFloat(JsonVariant out, double v, bool single) {
  if (single) out.set((float)v);
  else out.set(v);
}

// One CBOR item as JSON.
bool getJson(CborReader& r, const EdgeFieldSpec* f, const EdgeProfileRef* profile, JsonVariant out) {
  CborItem it;
  if (!r.next(it)) return false;
  const EdgeFieldDetail* d = detailOf(profile, f);
  double x;
  switch (it.major) {
    case 0:
    case 1:
      return setInt(out, it.major ? ~it.arg : it.arg, it.major, f, d);
    case 2:
      setBytes(out, it.data, (size_t)it.arg);
      return true;
    case 3:
      setText(out, it.data, (size_t)it.arg);
      return true;
    case 4: {
      JsonArray a = out.to<JsonArray>();
      for (uint64_t i = 0; i < it.arg; ++i)
        if (!getJson(r, d ? d->item : nullptr, profile, a.add<JsonVariant>())) return false;
      return true;
    }
    case 5: {
      JsonObject o = out.to<JsonObject>();
      for (uint64_t i = 0; i < it.arg; ++i) {
        CborItem k;
        if (!r.next(k)) return false;
        const EdgeFieldSpec* m = k.major == 0 && k.arg < 256 && d ? fieldByNumber(&d->fields, (uint8_t)k.arg) : nullptr;
        if (!m && k.major != 3) return false;
        JsonString name = m ? JsonString(m->name) : JsonString((const char*)k.data, (size_t)k.arg);
        if (!getJson(r, m, profile, o[name].to<JsonVariant>())) return false;
      }
      return true;
    }
  }
  if (it.info == 20 || it.info == 21) out.set(it.info == 21);
  else if (!cborNumber(it, x)) out.set(nullptr);
  else setFloat(out, x, it.info == 26);
  return true;
}

}  // namespace

std::string cborFromJson(const std::string& json, const EdgeValueSpec* spec, const EdgeProfileRef* profile) {
  JsonDocument d;
  deserializeJson(d, json);
  std::string out(4096, 0);
  CborWriter w((uint8_t*)&out[0], out.size());
  if (!putObject(w, d.as<JsonObjectConst>(), spec, profile) || w.overflow()) return std::string();
  out.resize(w.length());
  return out;
}

std::string jsonFromCbor(const std::string& cbor, const EdgeValueSpec* spec, const EdgeProfileRef* profile) {
  // The values as a field of type object with the profile's fields.
  static const EdgeFieldSpec kField = {1, EdgeT_Object, 0, 0, "v"};
  EdgeFieldDetail detail = {&kField, nullptr, 0, spec ? *spec : EdgeValueSpec{nullptr, 0, 0}, nullptr};
  std::vector<EdgeFieldDetail> details(1, detail);
  if (profile) details.insert(details.end(), profile->details, profile->details + profile->detailCount);
  EdgeProfileRef p{0, 0, {0}, nullptr, 0, details.data(), (uint8_t)details.size()};
  JsonDocument d;
  CborReader r((const uint8_t*)cbor.data(), cbor.size());
  if (!getJson(r, spec ? &kField : nullptr, spec ? &p : nullptr, d.to<JsonVariant>())) return "error";
  std::string s;
  serializeJson(d, s);
  return s;
}

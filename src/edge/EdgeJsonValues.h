// AgentRuntime Edge - the full build's edge between JSON (the wire) and typed values (the sketch API).
// SPDX-License-Identifier: MIT
//
// EdgeArgs and EdgeArray (EdgeFields.h) read a received JSON value in place, and valuesToJson writes what a sketch
// set. With a profile they also translate what JSON carries as names: field names and numbers, an enum's text and its
// index, base64 text and bytes. lite/EdgeCborValues.h is the Lite build's counterpart.
#pragma once

#include <ArduinoJson.h>

#include <forward_list>
#include <string>

#include "EdgeFieldTypes.h"

namespace edgecodec {
inline namespace EDGE_API_NS {

// Holds the bytes getBytes() decoded from base64, for as long as the handler runs.
typedef std::forward_list<std::string> ByteStore;

struct Map;
struct List;

// One received value.
struct Value {
  JsonVariantConst v;
  const EdgeFieldSpec* spec = nullptr;
  const EdgeProfileRef* profile = nullptr;
  ByteStore* bytes = nullptr;

  Value() {}
  Value(JsonVariantConst x, const EdgeFieldSpec* f, const EdgeProfileRef* p, ByteStore* b)
      : v(x), spec(f), profile(p), bytes(b) {}
  bool there() const { return !v.isNull(); }
  bool asBool(bool def) const;
  int64_t asInt(int64_t def) const;
  double asFloat(double def) const;
  EdgeStr asStr() const;
  EdgeStr asBytes() const;
  Map map(const EdgeProfileRef*) const;
  List list(const EdgeProfileRef*) const;
};

// A received object.
struct Map {
  JsonVariantConst v;
  const EdgeValueSpec* spec = nullptr;
  const EdgeProfileRef* profile = nullptr;
  ByteStore* bytes = nullptr;
  bool nested = false;  // an object inside a profile's value: its fields go by number, as in Lite

  Map() {}
  Map(JsonVariantConst x, const EdgeValueSpec* s, const EdgeProfileRef* p, ByteStore* b, bool inside = false)
      : v(x), spec(s), profile(p), bytes(b), nested(inside) {}
  Value self() const { return Value(v, nullptr, profile, bytes); }
  Value find(uint8_t number, const char* name) const;
};

// A received array.
struct List {
  JsonVariantConst v;
  const EdgeFieldSpec* item = nullptr;
  const EdgeProfileRef* profile = nullptr;
  ByteStore* bytes = nullptr;

  size_t length() const { return v.size(); }
  Value self() const { return Value(v, nullptr, profile, bytes); }
  Value at(size_t i) const { return Value(v[i], item, profile, bytes); }
};

}  // inline namespace EDGE_API_NS
}  // namespace edgecodec

inline namespace EDGE_API_NS {
class EdgeFieldsBase;
}

namespace EdgeProtocol {

// A received JSON object's values fit their profile fields. Always true without a spec (a device described in the
// sketch).
bool valuesFit(JsonVariantConst in, const EdgeValueSpec* spec, const EdgeProfileRef* profile);

// Values a sketch filled, as a JSON object. Returns 0; -1 when a value does not fit its field; -2 when the values did
// not fit their buffer or memory. mixed: names the profile does not have are allowed (results).
int valuesToJson(const EdgeFieldsBase& in, const EdgeValueSpec* spec, const EdgeProfileRef* profile, bool mixed, JsonDocument& out);

// Called once for the profile, before any of its values is read or written. True when every enum, object and array field
// has its detail entry. Headers generated before 0.5.0 have none, and without them the full build cannot name those
// values.
bool enableProfileValues(const EdgeProfileRef& profile);

}  // namespace EdgeProtocol

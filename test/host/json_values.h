// Test helpers of the full build: JSON texts in and out of the typed values (EdgeArgs, EdgeFields).
#pragma once

#include <string>

#include "edge/EdgeClient.h"
#include "edge/EdgeJsonValues.h"

// Sets every member of a JSON object. `members` must outlive the fields: they keep the names' pointers.
inline void fillJson(EdgeFieldsBase& f, JsonVariantConst members) {
  for (JsonPairConst kv : members.as<JsonObjectConst>()) {
    f.set(kv.key().c_str(), EdgeArgs(edgecodec::Map(members, nullptr, nullptr, nullptr)).value(kv.key().c_str()));
  }
}

// EdgeFields from a JSON text: relay->report(JsonFields(R"({"relay":true})")).
class JsonFields : public EdgeFields<4096> {
 public:
  explicit JsonFields(const char* json) {
    deserializeJson(_doc, json);
    fillJson(*this, _doc.as<JsonVariantConst>());
  }

 private:
  JsonDocument _doc;
};

// Received values as JSON text.
inline std::string jsonOf(const EdgeArgs& a) {
  EdgeFields<4096> f;
  f.set("v", a);
  JsonDocument d;
  EdgeProtocol::valuesToJson(f, nullptr, nullptr, false, d);
  std::string s;
  serializeJson(d["v"], s);
  return s;
}

#include "swap_platform.h"

#include <string.h>

#include <vector>

#include "edge/EdgeClient.h"
#include "heater_profile.h"
#include "wire_json.h"

namespace {

const EdgeValueSpec& specOf(Part part) {
  const EdgeResourceSpec& r = Heater::kProfile.resources[0];
  switch (part) {
    case Part::ConfigureArgs: return r.commands[0].args;
    case Part::ConfigureResult: return r.commands[0].result;
    case Part::SetModeArgs: return r.commands[1].args;
    case Part::SetModeResult: return r.commands[1].result;
    case Part::Alarm: return r.events[0].fields;
    case Part::State: break;
  }
  return r.state;
}

// The profile's next version: the same fields, and "new" as the last value of every enum.
const EdgeProfileRef& newerProfile() {
  static std::vector<std::vector<const char*>> values;
  static std::vector<EdgeFieldDetail> details;
  static EdgeProfileRef p = Heater::kProfile;
  if (details.empty()) {
    details.assign(p.details, p.details + p.detailCount);
    values.reserve(details.size());
    for (EdgeFieldDetail& d : details) {
      if (!d.valueCount) continue;
      values.emplace_back(d.values, d.values + d.valueCount);
      values.back().push_back("new");
      d.values = values.back().data();
      ++d.valueCount;
    }
    p.details = details.data();
  }
  return p;
}

// The heater's fixed values have one enum each: a byte of presence bits when it is optional, then its index.
std::string fixedFromMap(const std::string& map, const EdgeValueSpec& s) {
  bool req = s.fields[0].flags & kEdgeFieldRequired;
  if (map.size() != 3) return req ? "" : std::string(1, '\0');
  return (req ? "" : std::string(1, '\1')) + map.substr(2);
}
std::string mapFromFixed(const std::string& b, const EdgeValueSpec& s) {
  bool req = s.fields[0].flags & kEdgeFieldRequired;
  if (b.size() != (req ? 1u : 2u)) return "\xa0";
  return std::string("\xa1\x01", 2) + b.back();
}

}  // namespace

std::string encodePart(Part part, const std::string& json, bool newer) {
  EdgeValueSpec s = specOf(part);
  std::string map = cborFromJson(json, &s, newer ? &newerProfile() : &Heater::kProfile);
  return s.fixed ? fixedFromMap(map, s) : map;
}

std::string decodePart(Part part, const std::string& b) {
  EdgeValueSpec s = specOf(part);
  return jsonFromCbor(s.fixed ? mapFromFixed(b, s) : b, &s, &Heater::kProfile);
}

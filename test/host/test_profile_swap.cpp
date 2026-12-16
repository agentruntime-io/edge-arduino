// Changing the build by changing the #include, with a profile that has an enum, a nested object and arrays.
// run-host-tests.sh compiles this file twice: as it is (the full build's header) and with -DAPI_LITE. heater_profile.h is
// the header the platform generates (control-service internal/edge/testdata/profile_heater.h); the handlers, what they
// see and what the platform gets back are the same source lines for both builds.
#define EDGE_LITE_RESULT_BYTES 256  // room for this result; the full build's results grow and ignore it
#if defined(API_LITE)
#include "edge/lite/EdgeCore.h"
#else
#include "edge/EdgeClient.h"
#endif

#include "heater_profile.h"

#include <stdio.h>

#include <string>
#include <vector>

#include "FakeTransport.h"
#include "swap_platform.h"

#if defined(API_LITE) == defined(EDGE_PROFILE_DETAILS)
#error "the detail list belongs in the full build only"
#endif

static int g_failed = 0, g_checks = 0;
static void checkEq(const std::string& got, const std::string& want, int line) {
  ++g_checks;
  if (got == want) return;
  ++g_failed;
  printf("  FAIL line %d\n    got:  %s\n    want: %s\n", line, got.c_str(), want.c_str());
}
#define CHECK_EQ(a, b) checkEq((a), (b), __LINE__)
#define CHECK(c) checkEq((c) ? "true" : "false: " #c, "true", __LINE__)

// --- the sketch: not one line depends on the build ---

namespace H = Heater::Heater;
static std::string g_seen;  // what the last handler read
static std::string g_logged;
static std::vector<std::string> g_statuses;
static int g_badResult = 0;

static bool configure(const EdgeArgs& args, EdgeResult& result) {
  namespace A = H::Configure;
  char line[160];
  EdgeArgs limits = args.object(A::Limits);
  EdgeArray steps = args.array(A::Steps), days = args.array(A::Days);
  snprintf(line, sizeof line, "mode=%d low=%d high=%d label=%.*s unit=%d steps=", args.getEnum(A::Mode), (int)limits.getInt(A::LimitsFields::Low),
           (int)limits.getInt(A::LimitsFields::High, -99), (int)limits.getString(A::LimitsFields::Label).len,
           limits.getString(A::LimitsFields::Label).p ? limits.getString(A::LimitsFields::Label).p : "", limits.getEnum(A::LimitsFields::Unit, -1));
  g_seen = line;
  EdgeList<64> stepsOut, daysOut;
  for (size_t i = 0; i < steps.length(); ++i) {
    g_seen += std::to_string(steps.getInt(i)) + ",";
    stepsOut.add((int)steps.getInt(i) + 1);
  }
  g_seen += " days=";
  for (size_t i = 0; i < days.length(); ++i) {
    g_seen += std::to_string(days.getEnum(i)) + ",";
    daysOut.addEnum((uint8_t)days.getEnum(i));
  }
  if (g_badResult == 2) daysOut.addEnum(3);
  EdgeFields<64> limitsOut;
  limitsOut.set(A::Result::LimitsFields::Low, (int)limits.getInt(A::LimitsFields::Low) - 1);
  limitsOut.set(A::Result::LimitsFields::Label, "ok");
  limitsOut.setEnum(A::Result::LimitsFields::Unit, A::Result::LimitsFields::UnitValues::Fahrenheit);
  result.setEnum(A::Result::Mode, g_badResult == 1 ? 3 : (uint8_t)args.getEnum(A::Mode));
  result.set(A::Result::Limits, limitsOut);
  result.set(A::Result::Steps, stepsOut);
  result.set(A::Result::Days, daysOut);
  return true;
}
static bool setMode(const EdgeArgs& args, EdgeResult& result) {
  g_seen = "mode=" + std::to_string(args.getEnum(H::SetMode::Mode));
  return result.setEnum(H::SetMode::Result::Mode, (uint8_t)args.getEnum(H::SetMode::Mode));
}
static bool applyDesired(const EdgeArgs& desired, EdgeResult&) {
  g_seen = "desired=" + std::to_string(desired.getEnum(H::State::Mode));
  return true;
}
static void declare(EdgeClient& edge, const EdgeProfileRef& profile) {
  edge.useProfile(profile);
  edge.onCommand(H::index, H::Configure::id, configure);
  edge.onCommand(H::index, H::SetMode::id, setMode);
  edge.onDesired(H::index, applyDesired);
}

// --- the wire: the only part that knows the build ---

struct Device {
  FakeTransport t;
  EdgeClient edge{t};
  int seq = 0;

  explicit Device(const EdgeProfileRef& profile = Heater::kProfile) {
    g_seen.clear();
    g_badResult = 0;
    g_logged.clear();
    g_statuses.clear();
    edge.setLogger([](const char* l) { g_logged += std::string(l) + "\n"; });
    edge.onStatus([](EdgeStatus s, const char* d) { g_statuses.push_back(std::string(edgeStatusName(s)) + ": " + d); });
    declare(edge, profile);
    edge.begin("are_ep_test_secret");
    edge.loop();
    if (!t.connectCalls) return;
    t.open();
    edge.loop();
    welcome();
    edge.loop();
    clear();
  }
  // Runs a command; returns what the platform gets: "done {...}", "failed code" or "refused code".
  std::string run(uint8_t id, const std::string& args, bool newer = false) {
    g_seen.clear();
    clear();
    ++seq;
    command(id, args, newer);
    edge.loop();
    return answer(id);
  }
  void settle() {
    for (int i = 0; i < 12; ++i) t.now += 100, edge.loop();
  }

#if !defined(API_LITE)
  static JsonDocument parse(const std::string& s) {
    JsonDocument d;
    deserializeJson(d, s);
    return d;
  }
  static std::string text(JsonVariantConst v) {
    std::string s;
    serializeJson(v, s);
    return s;
  }
  void clear() { t.sent.clear(); }
  void welcome() {
    t.recv(R"({"v":2,"type":"welcome","epoch":1,"generation":1,"accepted":{"heater":["configure","set_mode"]},"queued":0})");
  }
  void command(uint8_t id, const std::string& args, bool) {
    t.recv(R"({"v":2,"type":"command","epoch":1,"seq":)" + std::to_string(seq) + R"(,"id":"c)" + std::to_string(seq) +
           R"(","resource":"heater","command":")" + (id == 1 ? "configure" : "set_mode") + R"(","args":)" + args + "}");
  }
  std::string answer(uint8_t) {
    JsonDocument d = parse(t.sent.empty() ? "{}" : t.last());
    if (d["type"] == "error") return "refused " + d["code"].as<std::string>();
    std::string s = d["status"].as<std::string>();
    return s + " " + (s == "done" ? text(d["result"]) : d["error"].as<std::string>());
  }
  void desired(const std::string& s, bool) { t.recv(R"({"v":2,"type":"desired","resource":"heater","state":)" + s + "}"); }
  std::string sent(const char* type) {
    std::string out;
    for (auto& f : t.sent) {
      JsonDocument d = parse(f);
      if (d["type"] == type) out += text(d[d["type"] == "event" ? "payload" : "state"]);
    }
    return out;
  }
#else
  static std::string be(uint32_t v, int n) {
    std::string s;
    while (n--) s += (char)(v >> (8 * n));
    return s;
  }
  void clear() { t.sentBin.clear(); }
  void frame(uint8_t op, const std::string& b) { t.recvBin(std::string(1, (char)op) + be((uint32_t)b.size(), 2) + b); }
  void welcome() {
    frame(0x02, be(1, 4) + be(1, 4) + be(120, 2) + be(0, 2) + std::string("\x00\x0a\x32\x14\x32\x08", 6) +
                    std::string("\x01\x01\x02\x01\x02\x00\x00\x00\x00", 9));
  }
  void command(uint8_t id, const std::string& args, bool newer) {
    frame(0x10, be((uint32_t)seq, 4) + be(1, 4) + be(0, 4) + be((uint32_t)seq, 4) + be(10000, 2) + std::string(1, '\0') + (char)id +
                    std::string(1, '\0') + encodePart(id == 1 ? Part::ConfigureArgs : Part::SetModeArgs, args, newer));
  }
  std::string answer(uint8_t id) {
    std::string f = t.sentBin.empty() ? "" : t.lastBin();
    if (f.size() > 3 && f[0] == 0x06) return std::string("refused ") + (f[3] == 28 ? "invalid_args" : std::to_string((int)f[3]));
    if (f.size() < 10 || f[0] != 0x11) return "nothing";
    uint8_t flags = (uint8_t)f[9];
    if (flags & 1) return "failed " + (flags & 32 ? f.substr(11, (uint8_t)f[10]) : "");
    return "done " + decodePart(id == 1 ? Part::ConfigureResult : Part::SetModeResult, f.substr(10));
  }
  void desired(const std::string& s, bool newer) { frame(0x24, std::string(1, '\0') + encodePart(Part::State, s, newer)); }
  std::string sent(const char* type) {
    std::string out;
    for (auto& f : t.sentBin) {
      if (f[0] == 0x20 && type[0] == 'e') out += decodePart(Part::Alarm, f.substr(f[3] & 4 ? 14 : 10));
      if (f[0] == 0x23 && type[0] == 's') out += decodePart(Part::State, f.substr(f[3] & 4 ? 13 : 9));
    }
    return out;
  }
#endif
};

// --- the checks: the same expectations for both builds ---

static void sameValuesAndResults() {
  Device d;
  CHECK_EQ(d.run(1, R"({"mode":"boost","limits":{"low":-5,"high":30,"label":"attic","unit":"celsius"},"steps":[1,2,250],"days":["wed","mon"]})"),
           R"(done {"mode":"boost","limits":{"low":-6,"label":"ok","unit":"fahrenheit"},"steps":[2,3,251],"days":["wed","mon"]})");
  CHECK_EQ(g_seen, "mode=2 low=-5 high=30 label=attic unit=0 steps=1,2,250, days=2,0,");
  CHECK_EQ(d.run(1, R"({"mode":"off","limits":{"low":7}})"),
           R"(done {"mode":"off","limits":{"low":6,"label":"ok","unit":"fahrenheit"},"steps":[],"days":[]})");
  CHECK_EQ(g_seen, "mode=0 low=7 high=-99 label= unit=-1 steps= days=");
  CHECK_EQ(d.run(2, R"({"mode":"eco"})"), R"(done {"mode":"eco"})");
  CHECK_EQ(g_seen, "mode=1");
  CHECK_EQ(d.run(2, "{}"), "refused invalid_args");
  CHECK_EQ(g_seen, "");
}

static void enumValuesOfANewerProfileAreRefused() {
  Device d;
  CHECK_EQ(d.run(2, R"({"mode":"new"})", true), "refused invalid_args");
  CHECK_EQ(g_seen, "");
  CHECK_EQ(d.run(1, R"({"mode":"new","limits":{"low":1}})", true), "refused invalid_args");
  CHECK_EQ(g_seen, "");
  CHECK_EQ(d.run(1, R"({"mode":"off","days":["mon","new"]})", true), "refused invalid_args");
  CHECK_EQ(g_seen, "");
  d.desired(R"({"mode":"new"})", true);
  d.settle();
  CHECK_EQ(g_seen, "");
  CHECK_EQ(d.sent("state"), "");
  d.desired(R"({"mode":"eco"})", false);
  d.settle();
  CHECK_EQ(g_seen, "desired=1");
  CHECK_EQ(d.sent("state"), R"({"mode":"eco"})");
  // An enum inside a nested object: the full build refuses it. Lite has no list of the nested fields, so the handler
  // gets the index as it came, 2, and never the first value.
  std::string got = d.run(1, R"({"mode":"off","limits":{"low":1,"unit":"new"}})", true);
#if !defined(API_LITE)
  CHECK_EQ(got, "refused invalid_args");
  CHECK_EQ(g_seen, "");
#else
  CHECK_EQ(g_seen, "mode=0 low=1 high=-99 label= unit=2 steps= days=");
#endif
}

static void enumValuesTheHeaderDoesNotHaveAreNotSent() {
  Device d;
  for (int bad : {1, 2}) {
    g_badResult = bad;
    CHECK_EQ(d.run(1, R"({"mode":"off","days":["mon"]})"), "failed invalid_result");
  }
  d.clear();
  EdgeFields<24> v;
  v.setEnum(H::Alarm::Kind, H::Alarm::KindValues::SensorLost);
  CHECK(d.edge.emit(H::index, H::Alarm::id, v).ok());
  v.setEnum(H::Alarm::Kind, 2);
  CHECK(!d.edge.emit(H::index, H::Alarm::id, v).ok());
  v.clear();
  v.setEnum(H::State::Mode, H::State::ModeValues::Boost);
  CHECK(d.edge.report(H::index, v));
  v.setEnum(H::State::Mode, 3);
  CHECK(!d.edge.report(H::index, v));
  d.settle();
  CHECK_EQ(d.sent("event"), R"({"kind":"sensor_lost"})");
  CHECK_EQ(d.sent("state"), R"({"mode":"boost"})");
}

// A header generated before 0.5.0 has no detail list. Lite does not need it; the full build stops and says what to do.
static void anOldHeaderIsRefusedByTheFullBuild() {
  EdgeProfileRef old{1200u, 1u, {1, 2, 3, 4, 5, 6, 7, 8}, Heater::detail::kResources, 1};
  Device d(old);
#if defined(API_LITE)
  CHECK_EQ(d.run(2, R"({"mode":"eco"})"), R"(done {"mode":"eco"})");
#else
  const std::string why = "profile_header_outdated: download the profile's Arduino header again";
  CHECK(d.t.connectCalls == 0 && d.edge.stopped());
  CHECK_EQ(g_statuses.empty() ? "" : g_statuses.back(), "invalid_capabilities: " + why);
  CHECK(g_logged.find(why) != std::string::npos);
  CHECK_EQ(d.edge.lastError(), why);
#endif
}

int main() {
  struct { const char* name; void (*fn)(); } tests[] = {
      {"same_values_and_results", sameValuesAndResults},
      {"enum_values_of_a_newer_profile_are_refused", enumValuesOfANewerProfileAreRefused},
      {"enum_values_the_header_does_not_have_are_not_sent", enumValuesTheHeaderDoesNotHaveAreNotSent},
      {"an_old_header_is_refused_by_the_full_build", anOldHeaderIsRefusedByTheFullBuild}};
  for (auto& t : tests) {
    int before = g_failed;
    t.fn();
    printf("%s %s\n", g_failed == before ? "PASS" : "FAIL", t.name);
  }
  printf("\n%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}

// The shared sketch API, tested once for both builds: run-host-tests.sh compiles this file with the full build's header
// and, with -DAPI_LITE, with the Lite core. Only the Wire struct (how a frame looks) knows which build it is. Every
// test that takes a Rig runs twice: with the device described in the sketch and with the same device as a profile.
#if defined(API_LITE)
#define EDGE_LITE_RESULT_BYTES 256
#include "edge/lite/EdgeCore.h"
#else
#include "edge/EdgeClient.h"
#endif

#include <stdio.h>

#include <algorithm>
#include <string>
#include <vector>

#include "FakeTransport.h"
#include "wire_json.h"

static int g_failed = 0, g_checks = 0;
static std::string g_test;
#define CHECK(c)                                                                       \
  do {                                                                                 \
    ++g_checks;                                                                        \
    if (!(c)) {                                                                        \
      ++g_failed;                                                                      \
      printf("  FAIL %s (%s:%d): %s\n", g_test.c_str(), __FILE__, __LINE__, #c);       \
    }                                                                                  \
  } while (0)
static void checkEq(const std::string& got, const std::string& want, int line) {
  ++g_checks;
  if (got == want) return;
  ++g_failed;
  printf("  FAIL %s (line %d)\n    got:  %s\n    want: %s\n", g_test.c_str(), line, got.c_str(), want.c_str());
}
#define CHECK_EQ(a, b) checkEq((a), (b), __LINE__)

// --- the test device, as a profile table (the generated header's shape) ---

static const EdgeFieldSpec kSetArgs[] = {{1, EdgeT_Bool, kEdgeFieldRequired, 0, "on"}, {2, EdgeT_U8, 0, 0, "level"}};
static const EdgeFieldSpec kSetResult[] = {{1, EdgeT_Bool, 0, 0, "on"}, {2, EdgeT_U8, 0, 0, "level"}};
static const EdgeFieldSpec kNested[] = {{1, EdgeT_Object, 0, 0, "cfg"},
                                        {2, EdgeT_Array, 0, 0, "levels"},
                                        {3, EdgeT_Enum, 0, 3, "mode"},
                                        {4, EdgeT_Array, 0, 0, "points"}};
static const EdgeFieldSpec kCfg[] = {{1, EdgeT_I32, 0, 0, "x"}, {2, EdgeT_Str, 0, 16, "label"}};
static const EdgeFieldSpec kLevel = {0, EdgeT_I16, 0, 0, nullptr};
static const EdgeFieldSpec kPoint = {0, EdgeT_Object, 0, 0, nullptr};
static const char* const kModes[] = {"off", "auto", "on"};
static const EdgeFieldDetail kDetails[] = {{&kNested[0], nullptr, 0, {kCfg, 2, 0}, nullptr},
                                           {&kNested[1], nullptr, 0, {nullptr, 0, 0}, &kLevel},
                                           {&kNested[2], kModes, 3, {nullptr, 0, 0}, nullptr},
                                           {&kNested[3], nullptr, 0, {nullptr, 0, 0}, &kPoint},
                                           {&kPoint, nullptr, 0, {kCfg, 2, 0}, nullptr}};
static const EdgeFieldSpec kMiscResult[] = {{1, EdgeT_Str, 0, 0, "text"}, {2, EdgeT_I8, 0, 0, "n"}};
static const EdgeCommandSpec kCommands[] = {{1, "set", {kSetArgs, 2, 1}, {kSetResult, 2, 1}},
                                            {2, "nested", {kNested, 4, 0}, {kNested, 4, 0}},
                                            {3, "misc", {nullptr, 0, 0}, {kMiscResult, 2, 0}}};
static const EdgeFieldSpec kPressed[] = {{1, EdgeT_U16, 0, 0, "count"}};
static const EdgeFieldSpec kReading[] = {{1, EdgeT_F64, kEdgeFieldRequired, 0, "celsius"}, {2, EdgeT_Str, 0, 0, "note"}};
static const EdgeEventSpec kEvents[] = {{1, "pressed", {kPressed, 1, 1}}, {2, "reading", {kReading, 2, 0}}};
static const EdgeFieldSpec kState[] = {{1, EdgeT_Bool, 0, 0, "on"}, {2, EdgeT_U8, 0, 0, "level"}};
static const EdgeResourceSpec kResources[] = {{0, "dev", kCommands, 3, kEvents, 2, {kState, 2, 1}},
                                              {1, "other", nullptr, 0, kEvents, 1, {nullptr, 0, 0}}};
static const EdgeProfileRef kProfile{1042u, 3u, {1, 2, 3, 4, 5, 6, 7, 8}, kResources, 2, kDetails, 5};

static const char* const kSetSchema =
    R"({"type":"object","properties":{"on":{"type":"boolean"},"level":{"type":"integer"},"required":{"type":"string"}},"required":["on"]})";

// --- the wire ---

struct Answer {
  std::string status, result, error;
  bool truncated = false;
  std::string str() const { return status + (truncated ? " truncated" : "") + (error.empty() ? "" : " " + error) + (result.empty() ? "" : " " + result); }
};

static std::vector<std::string> g_status;

#if !defined(API_LITE)
struct Wire {
  FakeTransport& t;
  bool profile;
  int seq = 0;
  static JsonDocument parse(const std::string& s) {
    JsonDocument d;
    deserializeJson(d, s);
    return d;
  }
  static std::string text(JsonVariantConst v) {
    std::string s;
    if (!v.isNull()) serializeJson(v, s);
    return s;
  }
  void welcome(int queued = 0) {
    t.recv(R"({"v":2,"type":"welcome","epoch":1,"generation":1,"accepted":{"dev":["set","nested","misc"]},"queued":)" +
           std::to_string(queued) + "}");
  }
  void refuseProfile() { t.recv(R"({"v":2,"type":"error","code":"unknown_profile","message":"no"})"); }
  void command(uint8_t cmd, const std::string& args) {
    ++seq;
    t.recv(R"({"v":2,"type":"command","epoch":1,"seq":)" + std::to_string(seq) + R"(,"id":"c)" + std::to_string(seq) +
           R"(","resource":"dev","command":")" + kCommands[cmd - 1].name + R"(","args":)" + args + "}");
  }
  Answer answer(uint8_t) {
    Answer a;
    JsonDocument d = parse(t.last());
    if (d["type"] == "error") a.status = "refused", a.error = d["code"].as<std::string>();
    if (d["type"] != "ack") return a;
    a.status = d["status"].as<std::string>();
    a.error = d["error"] | "";
    a.result = text(d["result"]);
    if (a.result == "{}") a.result.clear();
    a.truncated = d["result_truncated"] | false;
    return a;
  }
  void desired(const std::string& s) { t.recv(R"({"v":2,"type":"desired","resource":"dev","state":)" + s + "}"); }
  std::vector<std::string> sent(const char* type, const char* member) {
    std::vector<std::string> out;
    for (auto& f : t.sent) {
      JsonDocument d = parse(f);
      if (d["type"] == type) out.push_back((member[0] == 'p' ? d["event"].as<std::string>() + " " : "") + text(d[member]));
    }
    return out;
  }
  std::vector<std::string> events() { return sent("event", "payload"); }
  std::vector<std::string> states() { return sent("state", "state"); }
  void clear() { t.sent.clear(); }
};
#else
struct Wire {
  FakeTransport& t;
  bool profile;
  int seq = 0;

  // A fixed value (a profile's) as the CBOR map of the same fields, and back.
  static std::string recode(const std::string& in, const EdgeValueSpec& from, const EdgeValueSpec& to) {
    EdgeArgs a((const uint8_t*)in.data(), in.size(), &from);
    EdgeFields<256> f;
    for (uint8_t i = 0; i < from.count; ++i) {
      uint8_t n = from.fields[i].n;
      if (!a.has(n)) continue;
      if (from.fields[i].type == EdgeT_Bool) f.set(n, a.getBool(n));
      else f.set(n, (long long)a.getInt(n));
    }
    uint8_t out[256];
    int len = f.write(&to, false, out, sizeof out);
    if (len == 0 && !to.fixed) return "\xa0";  // nothing set
    return std::string((char*)out, len > 0 ? (size_t)len : 0);
  }
  std::string encode(const std::string& json, const EdgeValueSpec& spec) {
    if (!profile) return cborFromJson(json, nullptr, nullptr);
    std::string c = cborFromJson(json, &spec, &kProfile);
    return spec.fixed ? recode(c, EdgeValueSpec{spec.fields, spec.count, 0}, spec) : c;
  }
  std::string decode(const std::string& b, const EdgeValueSpec& spec) {
    if (b.empty()) return "";
    if (!profile) return jsonFromCbor(b, nullptr, nullptr);
    EdgeValueSpec map{spec.fields, spec.count, 0};
    return jsonFromCbor(spec.fixed ? recode(b, spec, map) : b, &map, &kProfile);
  }
  static std::string be(uint32_t v, int n) {
    std::string s;
    while (n--) s += (char)(v >> (8 * n));
    return s;
  }
  void frame(uint8_t op, const std::string& body) { t.recvBin(std::string(1, (char)op) + be((uint32_t)body.size(), 2) + body); }
  void welcome(int queued = 0) {
    frame(0x02, be(1, 4) + be(1, 4) + be(120, 2) + be((uint32_t)queued, 2) + std::string("\x00\x0a\x32\x14\x32\x08", 6) +
                    std::string("\x02\x01\x03\x01\x02\x03\x00\x00\x00\x00\x00\x00", 12));
  }
  void refuseProfile() { frame(0x06, std::string("\x2a\x00", 2)); }
  void command(uint8_t cmd, const std::string& args) {
    ++seq;
    frame(0x10, be((uint32_t)seq, 4) + be(1, 4) + be(0, 4) + be((uint32_t)seq, 4) + be(10000, 2) + std::string(1, '\0') +
                    (char)cmd + std::string(1, '\0') + encode(args, kCommands[cmd - 1].args));
  }
  Answer answer(uint8_t cmd) {
    Answer a;
    std::string f = t.lastBin();
    if (f.size() > 3 && f[0] == 0x06) {
      a.status = "refused";
      a.error = f[3] == 28 ? "invalid_args" : f[3] == 30 ? "not_accepted" : std::to_string((int)f[3]);
    }
    if (f.size() < 10 || f[0] != 0x11) return a;
    uint8_t flags = (uint8_t)f[9];
    a.status = flags & 1 ? "failed" : "done";
    a.truncated = flags & 16;
    size_t p = 10;
    if (flags & 32) a.error = f.substr(p + 1, (uint8_t)f[p]), p += 1 + (uint8_t)f[p];
    if (flags & 64) a.result = decode(f.substr(p), kCommands[cmd - 1].result);
    if (a.status == "failed" && a.error.empty()) a.error = "failed";  // JSON spells it out
    return a;
  }
  void desired(const std::string& s) { frame(0x24, std::string(1, '\0') + encode(s, kResources[0].state)); }
  std::vector<std::string> events() {
    std::vector<std::string> out;
    for (auto& f : t.sentBin) {
      if (f[0] != 0x20) continue;
      const EdgeEventSpec& e = kEvents[(uint8_t)f[9] - 1];
      std::string payload = f[3] & 64 ? decode(f.substr(f[3] & 4 ? 14 : 10), e.fields) : "";
      out.push_back(std::string(e.name) + " " + (payload.empty() ? "{}" : payload));
    }
    return out;
  }
  std::vector<std::string> states() {
    std::vector<std::string> out;
    for (auto& f : t.sentBin)
      if (f[0] == 0x23) out.push_back(decode(f.substr(f[3] & 4 ? 13 : 9), kResources[0].state));
    return out;
  }
  void clear() { t.sentBin.clear(); }
};
#endif

// --- the sketch, the same for both builds ---

static int g_runs = 0;
static EdgeHandler g_misc;
static EdgeHandler g_desired;

struct Pin {
  int number;
  bool on;
};
static Pin g_pin{7, false};

static bool setPin(void* ctx, const EdgeArgs& args, EdgeResult& result) {
  ++g_runs;
  Pin* pin = (Pin*)ctx;
  pin->on = args.getBool("on");
  result.set("on", pin->on);
  if (args.has("level")) result.set("level", (int)args.getInt("level"));
  return true;
}
static bool g_profile = false;
static bool nested(const EdgeArgs& args, EdgeResult& result) {
  ++g_runs;
  EdgeArgs cfg = args.object("cfg");
  EdgeFields<64> out;
  if (g_profile) {  // inside an object, a profile's fields go by number in both builds
    CHECK(!cfg.has("x") && cfg.getInt("x", 77) == 77 && cfg.getString("label").p == nullptr);
    out.set(1, (long long)cfg.getInt(1) + 1);
    out.set(2, cfg.getString(2));
  } else {
    out.set("x", (long long)cfg.getInt("x") + 1);
    out.set("label", cfg.getString("label"));
  }
  result.set("cfg", out);
  EdgeArray levels = args.array("levels");
  EdgeList<64> doubled;
  for (size_t i = 0; i < levels.length(); ++i) doubled.add((int)levels.getInt(i) * 2);
  result.set("levels", doubled);
  return true;
}
static bool misc(const EdgeArgs& args, EdgeResult& result) { return ++g_runs, g_misc(args, result); }
static bool desiredHandler(const EdgeArgs& desired, EdgeResult& state) { return g_desired(desired, state); }

struct Rig {
  FakeTransport t;
  EdgeClient edge{t};
  Wire wire;
  bool profile;

  explicit Rig(bool withProfile, bool declare = true) : wire{t, withProfile}, profile(withProfile) {
    g_status.clear();
    g_runs = 0;
    g_profile = profile;
    g_pin.on = false;
    edge.onStatus([](EdgeStatus s, const char* detail) { g_status.push_back(std::string(edgeStatusName(s)) + ":" + detail); });
    edge.setFirmwareVersion("api-1.0");
    if (!declare) return;
    if (profile) {
      edge.useProfile(kProfile);
      CHECK(edge.onCommand(0, 1, setPin, &g_pin));
      CHECK(edge.onCommand(0, 2, nested));
      CHECK(edge.onCommand(0, 3, misc));
      CHECK(edge.onDesired(0, desiredHandler));
    } else {
      EdgeCommandOptions queued;
      queued.delivery = "queue_until_expiry";
      queued.maxQueueS = 600;
      auto& dev = edge.device("dev", "Test device");
      dev.command("set", kSetSchema, "undoable", setPin, &g_pin, "Switch the pin", queued)
          .command("nested", R"({"type":"object"})", "read_only", nested, "Nested values")
          .command("misc", R"({"type":"object"})", nullptr, misc);
      dev.event("pressed").event("reading", R"({"type":"object"})", "A reading", EdgeEventOptions());
      dev.state(R"({"type":"object"})").onDesired(desiredHandler);
      edge.device("other").event("pressed");
    }
  }
  void up(int queued = 0) {
    CHECK(edge.begin("are_ep_test_secret"));
    edge.loop();
    t.open();
    edge.loop();
    wire.welcome(queued);
    edge.loop();
    wire.clear();
  }
  Answer run(uint8_t cmd, const char* args) {
    wire.command(cmd, args);
    edge.loop();
    return wire.answer(cmd);
  }
  void advance(uint32_t ms) {
    for (uint32_t d = 0; d < ms; d += 100) t.now += 100, edge.loop();
  }
};

struct T {
  const char* name;
  void (*fn)(bool profile);
};
static std::vector<T>& tests() {
  static std::vector<T> v;
  return v;
}
#define TEST(name)                                                     \
  static void name(bool profile);                                      \
  static const bool reg_##name = (tests().push_back({#name, name}), true); \
  static void name(bool profile)

TEST(a_command_gets_its_arguments_and_answers_its_result) {
  Rig r(profile);
  r.up();
  CHECK_EQ(r.run(1, R"({"on":true,"level":200})").str(), R"(done {"on":true,"level":200})");
  CHECK(g_runs == 1 && g_pin.on);
  CHECK_EQ(r.run(1, R"({"on":false})").str(), R"(done {"on":false})");
  CHECK(!g_pin.on);
}

TEST(a_missing_required_argument_is_refused_without_running) {
  Rig r(profile);
  r.up();
  CHECK_EQ(r.run(1, R"({"level":3})").str(), "refused invalid_args");
  CHECK_EQ(r.run(1, "{}").str(), "refused invalid_args");
  if (!profile) CHECK_EQ(r.run(1, R"({"on":null})").str(), "refused invalid_args");
  CHECK(g_runs == 0);
  CHECK_EQ(r.run(1, R"({"on":true})").str(), R"(done {"on":true})");
}

TEST(wrong_types_read_as_the_default) {
  if (profile) return;  // with a profile the platform (and the full build) checks every type
  Rig r(profile);
  r.up();
  g_misc = [](const EdgeArgs& a, EdgeResult& res) {
    CHECK(a.has("text") && a.getInt("text", 7) == 7 && a.getBool("text", true) && a.getFloat("text", 1.5) == 1.5);
    CHECK(a.getBool("n", true) && !a.getBool("n") && a.getString("n").p == nullptr && a.getInt("n") == 3);
    CHECK(a.getInt("on", -2) == -2 && a.getBool("on"));
    CHECK(!a.object("n").value().has() && a.object("text").getInt("x", 4) == 4);
    CHECK(a.array("n").length() == 0 && a.array("obj").length() == 0 && !a.object("arr").value().has());
    CHECK(!a.has("gone") && !a.has("nothing") && a.getInt("nothing", 9) == 9);
    CHECK(a.getFloat("f") == 2.25 && a.getInt("f") == 2 && a.getFloat("n") == 3.0);
    res.set("n", 1);
    return true;
  };
  CHECK_EQ(r.run(3, R"({"text":"12","n":3,"on":true,"nothing":null,"obj":{"x":1},"arr":[1],"f":2.25})").str(), R"(done {"n":1})");
}

TEST(nested_values_are_read_and_written) {
  Rig r(profile);
  r.up();
  CHECK_EQ(r.run(2, R"({"cfg":{"x":-5,"label":"pump"},"levels":[1,-2,300],"mode":"auto"})").str(),
           R"(done {"cfg":{"x":-4,"label":"pump"},"levels":[2,-4,600]})");
  // Missing nested fields read as empty.
  CHECK_EQ(r.run(2, "{}").str(), R"(done {"cfg":{"x":1,"label":""},"levels":[]})");
}

TEST(objects_in_arrays_copies_and_enums) {
  Rig r(profile);
  if (profile) {
    r.edge.onCommand(0, 2, [](const EdgeArgs& a, EdgeResult& res) {
      CHECK(a.getEnum("mode") == 2 && a.getEnum(3) == 2);
      res.setEnum("mode", 1);
      EdgeFields<32> p;
      p.set(1, 9);  // by number, as the generated header's constants
      p.set(2, "b");
      EdgeList<96> points;
      points.add(p);
      CHECK(a.array("points").object(1).getInt(1) == 4);
      points.add(p);
      res.set("points", points);
      res.set("cfg", a.object("cfg"));  // copied as received
      return true;
    });
  } else {
    r.edge.find("dev")->command("points", "{}", "read_only", nested);  // more commands may follow later
    g_misc = [](const EdgeArgs& a, EdgeResult& res) {
      CHECK(a.getString("mode").equals("on"));
      res.set("mode", "auto");
      EdgeFields<32> p;
      p.set("x", 9);
      p.set("label", "b");
      EdgeList<96> points;
      points.add(p);
      points.add(p);
      CHECK(a.array("points").object(1).getInt("x") == 4);
      res.set("points", points);
      res.set("cfg", a.object("cfg"));
      return true;
    };
  }
  r.up();
  CHECK_EQ(r.run(profile ? 2 : 3, R"({"mode":"on","points":[{"x":3},{"x":4}],"cfg":{"x":1,"label":"c"}})").str(),
           R"(done {"mode":"auto","points":[{"x":9,"label":"b"},{"x":9,"label":"b"}],"cfg":{"x":1,"label":"c"}})");
}

TEST(any_received_value_can_be_passed_on) {
  Rig r(profile);
  r.up();
  g_misc = [](const EdgeArgs& a, EdgeResult& res) {
    res.set("n", a.value("n"));
    res.set("text", a.value("text"));
    CHECK(!a.value("gone").has() && !res.set("gone", a.value("gone")));  // nothing to pass on
    EdgeList<64> all;
    all.add(a.value("n"));
    all.add(a.value("text"));
    all.add(a.value("gone"));
    res.set("all", all);
    return true;
  };
  CHECK_EQ(r.run(3, R"({"n":-7,"text":"t"})").str(), R"(done {"n":-7,"text":"t","all":[-7,"t"]})");
  if (profile) return;
  // Every type, in a device described in the sketch.
  g_misc = [](const EdgeArgs& a, EdgeResult& res) {
    for (const char* k : {"obj", "arr", "on", "big", "f", "none"}) CHECK(res.set(k, a.value(k)));
    CHECK(!a.value("none").has());
    res.set("item", a.array("arr").value(1));
    return true;
  };
  CHECK_EQ(r.run(3, R"({"obj":{"x":[1]},"arr":[1,"b"],"on":true,"big":4000000000,"f":2.5,"none":null})").str(),
           R"(done {"obj":{"x":[1]},"arr":[1,"b"],"on":true,"big":4000000000,"f":2.5,"none":null,"item":"b"})");
}

TEST(an_oversized_result_is_done_and_truncated) {
  Rig r(profile);
  r.up();
  g_misc = [](const EdgeArgs&, EdgeResult& res) {
    res.set("n", 1);
    CHECK(!res.set("text", std::string(70000, 'x').c_str()));
    return true;
  };
  CHECK_EQ(r.run(3, "{}").str(), "done truncated");
}

TEST(a_failed_command_says_why) {
  Rig r(profile);
  r.up();
  g_misc = [](const EdgeArgs&, EdgeResult& res) {
    res.set("n", 1);
    res.fail("valve_stuck");
    CHECK(!res.set("n", 2));  // nothing is added to a failure
    return true;              // fail() is enough
  };
  CHECK_EQ(r.run(3, "{}").str(), "failed valve_stuck");
  g_misc = [](const EdgeArgs&, EdgeResult& res) { return res.set("n", 1), false; };
  CHECK_EQ(r.run(3, "{}").str(), "failed failed");  // no reason given, and no values
  g_misc = [](const EdgeArgs&, EdgeResult& res) { return res.fail(std::string(200, 'e').c_str()), false; };
  CHECK_EQ(r.run(3, "{}").str(), "failed " + std::string(64, 'e'));
}

TEST(the_last_value_set_wins) {
  Rig r(profile);
  r.up();
  g_misc = [](const EdgeArgs&, EdgeResult& res) {
    res.set("n", 1);
    res.set("text", "a");
    res.set("n", 2);
    return true;
  };
  CHECK_EQ(r.run(3, "{}").str(), R"(done {"text":"a","n":2})");
}

TEST(a_result_that_does_not_fit_its_field_fails) {
  if (!profile) return;
  Rig r(profile);
  r.up();
  g_misc = [](const EdgeArgs&, EdgeResult& res) { return res.set("n", 1000); };  // int8
  CHECK_EQ(r.run(3, "{}").str(), "failed invalid_result");
  g_misc = [](const EdgeArgs&, EdgeResult& res) { return res.set("text", true); };
  CHECK_EQ(r.run(3, "{}").str(), "failed invalid_result");
  g_misc = [](const EdgeArgs&, EdgeResult& res) { return res.set("extra", 5); };  // results may carry more
  CHECK_EQ(r.run(3, "{}").str(), R"(done {"extra":5})");
}

TEST(emit_says_what_happened) {
  Rig r(profile);
  EdgeResource& dev = *r.edge.find("dev");
  EdgeFields<48> p;
  p.set("count", 3);
  CHECK(dev.emit("pressed", p) == EdgeEmit::NotAccepted);  // before begin()
  CHECK_EQ(r.edge.lastError(), "not_ready");
  r.edge.begin("are_ep_test_secret");
  EdgeEmit e = dev.emit("pressed", p);  // before the first connection: kept
  CHECK(e.ok() && e == EdgeEmit::BufferedVolatile);
  CHECK_EQ(e.name(), "buffered_volatile");
  r.up();
  r.wire.clear();
  CHECK(dev.emit("pressed").ok());
  e = dev.emit("nope", p);
  CHECK(!e.ok() && e == EdgeEmit::NotAccepted);
  CHECK_EQ(e.name(), "not_accepted");
  CHECK_EQ(r.edge.lastError(), "unknown_event");
  CHECK(r.edge.emit(0, 9, p) == EdgeEmit::NotAccepted && r.edge.emit(9, 1, p) == EdgeEmit::NotAccepted);
  CHECK(r.edge.find("other")->emit("pressed", p) == EdgeEmit::NotAccepted);  // the platform did not accept it
  CHECK_EQ(r.edge.lastError(), "not_accepted");
  EdgeFields<16> small;
  CHECK(!small.set("count", "longer than 16 bytes") && small.overflow());
  e = dev.emit("pressed", small);
  CHECK(e == EdgeEmit::RejectedSize);
  CHECK_EQ(e.name(), "rejected_size");
  if (profile) {
    EdgeFields<48> bad;
    bad.set("count", 70000);  // uint16
    CHECK(dev.emit("pressed", bad) == EdgeEmit::NotAccepted);
    CHECK_EQ(r.edge.lastError(), "invalid_payload");
    bad.clear();
    bad.set("counter", 1);  // not a field of the event
    CHECK(dev.emit("pressed", bad) == EdgeEmit::NotAccepted);
  }
}

TEST(events_carry_their_payload_by_name_and_number) {
  Rig r(profile);
  r.up();
  EdgeFields<64> p;
  p.set("count", 42);
  CHECK(r.edge.find("dev")->emit("pressed", p).ok());
  CHECK(r.edge.emit(0, 1, p).ok());
  EdgeFields<64> reading;
  reading.set("celsius", 21.5);
  reading.set("note", "ok");
  CHECK(r.edge.emit(0, 2, reading).ok());
  CHECK(r.edge.emit(0, 1).ok());
  r.edge.loop();
  std::vector<std::string> want = {R"(pressed {"count":42})", R"(pressed {"count":42})", R"(reading {"celsius":21.5,"note":"ok"})",
                                   "pressed {}"};
  std::vector<std::string> got = r.wire.events();
  CHECK(got.size() == want.size());
  for (size_t i = 0; i < got.size() && i < want.size(); ++i) CHECK_EQ(got[i], want[i]);
}

TEST(state_is_reported_by_name_and_number) {
  Rig r(profile);
  r.up();
  EdgeFields<64> s;
  s.set("on", true);
  s.set("level", 5);
  CHECK(r.edge.find("dev")->report(s));
  r.edge.loop();
  s.set("level", 6);
  CHECK(r.edge.report(0, s));
  r.advance(1200);
  std::vector<std::string> got = r.wire.states();
  CHECK(got.size() == 2);
  if (got.size() == 2) {
    CHECK_EQ(got[0], R"({"on":true,"level":5})");
    CHECK_EQ(got[1], R"({"on":true,"level":6})");
  }
  EdgeFields<16> small;
  small.set("level", "longer than 16 bytes");
  CHECK(!r.edge.report(0, small));
  CHECK(!r.edge.report(9, s));
}

TEST(desired_state_is_applied_and_reported) {
  Rig r(profile);
  g_desired = [](const EdgeArgs& d, EdgeResult&) { return d.has("on") && d.getBool("on"); };
  r.up();
  EdgeFields<64> s;
  s.set("on", false);
  s.set("level", 5);
  r.edge.report(0, s);
  r.advance(1200);
  r.wire.clear();
  r.wire.desired(R"({"on":true})");
  r.advance(1200);
  std::vector<std::string> got = r.wire.states();
  CHECK(got.size() == 1);
  if (got.size() == 1) CHECK(got[0] == R"({"on":true,"level":5})" || got[0] == R"({"level":5,"on":true})");  // merged
  // The handler's own reading goes instead, also when it could not apply the state.
  r.wire.clear();
  g_desired = [](const EdgeArgs&, EdgeResult& state) { return state.set("on", false), false; };
  r.wire.desired(R"({"on":true})");
  r.advance(1200);
  got = r.wire.states();
  CHECK(got.size() == 1);
  if (got.size() == 1) CHECK_EQ(got[0], R"({"on":false})");
  r.wire.clear();
  g_desired = [](const EdgeArgs&, EdgeResult&) { return false; };
  r.wire.desired(R"({"on":true})");
  r.advance(1200);
  CHECK(r.wire.states().empty());
}

TEST(status_names_and_details) {
  Rig r(profile);
  r.up();
  std::vector<std::string> want = {"connecting:", "connected:", "ready:"};
  CHECK(g_status == want);
  CHECK(r.edge.ready() && !r.edge.stopped());
  CHECK(r.edge.heartbeatS() >= 30);
  r.t.drop();
  CHECK_EQ(g_status.back(), "disconnected:");
  CHECK(!r.edge.ready());
  r.advance(3000);
  r.t.refuse(401);
  CHECK_EQ(g_status.back(), "unauthorized:401");
  r.edge.setKey("are_ep_new");
  r.edge.loop();
  CHECK_EQ(r.t.auth, "Bearer are_ep_new");
  r.edge.end();
  int calls = r.t.connectCalls;
  r.advance(120000);
  CHECK(r.t.connectCalls == calls);
}

TEST(a_refused_profile_is_tried_again_later) {
  if (!profile) return;
  Rig r(profile);
  r.edge.begin("are_ep_test_secret");
  r.edge.loop();
  r.t.open();
  r.edge.loop();
  r.wire.refuseProfile();
  r.edge.loop();
  CHECK_EQ(g_status.back(), "profile_refused:unknown_profile");
  CHECK_EQ(r.edge.lastError(), "unknown_profile");
  r.t.drop();
  CHECK(!r.edge.stopped());
  int calls = r.t.connectCalls;
  r.advance(149000);
  CHECK(r.t.connectCalls == calls);
  r.advance(2000);
  CHECK(r.t.connectCalls == calls + 1);
}

static void expectDeclarationError(Rig& r, const char* code) {
  r.edge.begin("are_ep_test_secret");
  r.edge.loop();
  CHECK_EQ(g_status.empty() ? "" : g_status.back(), std::string("invalid_capabilities:") + code);
  CHECK(r.edge.stopped() && r.t.connectCalls == 0);
}

TEST(wrong_declarations_stop_the_client_with_a_reason) {
  {
    Rig r(profile);
    if (profile) CHECK(!r.edge.onCommand(0, 9, nested));
    else CHECK(!r.edge.onCommand(0, 1, nested));  // numbers are for profiles: use command()
    expectDeclarationError(r, "unknown_command");
  }
  {
    Rig r(profile);
    CHECK(!r.edge.onDesired(7, desiredHandler));
    expectDeclarationError(r, "unknown_resource");
  }
  if (profile) {
    Rig r(profile);
    r.edge.device("dev").command("more", "{}", "final", nested);
    expectDeclarationError(r, "profile_and_device");
    Rig q(profile);
    q.edge.device("new");
    expectDeclarationError(q, "unknown_resource");
  } else {
    Rig r(profile);
    r.edge.useProfile(kProfile);
    expectDeclarationError(r, "profile_and_device");
  }
}

TEST(resources_are_found_by_key_and_know_their_number) {
  Rig r(profile);
  CHECK(r.edge.find("nope") == nullptr);
  EdgeResource* other = r.edge.find("other");
  CHECK(other && other->index() == 1 && std::string(other->key()) == "other");
  CHECK(&r.edge.device("other") == other);  // the same resource, not a second one
  r.up();
  CHECK(r.edge.accepted("dev") && r.edge.accepted("dev", "set") && !r.edge.accepted("dev", "nope") && !r.edge.accepted("other"));
  CHECK(r.edge.accepted(0) && r.edge.accepted(0, 1) && !r.edge.accepted(0, 9) && !r.edge.accepted(1));
}

TEST(idle_and_sleep) {
  Rig r(profile);
  r.up(1);
  CHECK(r.edge.queuedCommands() == 1 && !r.edge.idle());
  r.run(1, R"({"on":true})");
  CHECK(r.edge.idle());
  CHECK(!r.edge.sleep(0) && !r.edge.sleep(8 * 24 * 3600));
  CHECK(r.edge.sleep(300));
  CHECK_EQ(g_status.back(), "asleep:");
  CHECK(!r.edge.ready());
  int calls = r.t.connectCalls;
  r.advance(299000);
  CHECK(r.t.connectCalls == calls);
  r.advance(2000);
  CHECK(r.t.connectCalls == calls + 1);
}

int main() {
  for (auto& t : tests()) {
    int before = g_failed;
    for (bool profile : {false, true}) {
      g_test = std::string(t.name) + (profile ? " (profile)" : " (described in the sketch)");
      t.fn(profile);
    }
    printf("%s %s\n", g_failed == before ? "PASS" : "FAIL", t.name);
  }
  printf("\n%zu tests in two modes, %d checks, %d failed\n", tests().size(), g_checks, g_failed);
  return g_failed ? 1 : 0;
}

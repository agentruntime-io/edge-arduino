// Host tests of the protocol core, one group per rule of the conformance checklist (PORTING.md section 6).
// Build and run: scripts/run-host-tests.sh
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

#include "FakeTransport.h"
#include "json_values.h"
#include "edge/EdgeClient.h"

static int g_failed = 0, g_checks = 0;
static const char* g_test = "";

#define CHECK(cond)                                                                 \
  do {                                                                              \
    ++g_checks;                                                                     \
    if (!(cond)) {                                                                  \
      ++g_failed;                                                                   \
      printf("  FAIL %s (%s:%d): %s\n", g_test, __FILE__, __LINE__, #cond);         \
    }                                                                               \
  } while (0)
#define CHECK_EQ(a, b)                                                                                           \
  do {                                                                                                           \
    ++g_checks;                                                                                                  \
    auto _a = (a);                                                                                               \
    auto _b = (b);                                                                                               \
    if (!(_a == _b)) {                                                                                           \
      ++g_failed;                                                                                                \
      printf("  FAIL %s (%s:%d): %s == %s\n    got: %s\n    want: %s\n", g_test, __FILE__, __LINE__, #a, #b, \
             toStr(_a).c_str(), toStr(_b).c_str());                                                              \
    }                                                                                                            \
  } while (0)

inline std::string toStr(const std::string& s) { return s; }
inline std::string toStr(const char* s) { return s ? s : "(null)"; }
inline std::string toStr(long long v) { return std::to_string(v); }
inline std::string toStr(int v) { return std::to_string(v); }
inline std::string toStr(unsigned v) { return std::to_string(v); }
inline std::string toStr(unsigned long v) { return std::to_string(v); }
inline std::string toStr(unsigned long long v) { return std::to_string(v); }
inline std::string toStr(bool v) { return v ? "true" : "false"; }

struct Test {
  const char* name;
  std::function<void()> fn;
};
static std::vector<Test>& tests() {
  static std::vector<Test> t;
  return t;
}
struct Reg {
  Reg(const char* n, std::function<void()> f) { tests().push_back({n, f}); }
};
#define TEST(name)                       \
  static void name();                    \
  static Reg reg_##name(#name, &name);   \
  static void name()

static JsonDocument parse(const std::string& s) {
  JsonDocument d;
  deserializeJson(d, s, DeserializationOption::NestingLimit(40));
  return d;
}

static const char* kRelaySchema =
    R"({"type":"object","properties":{"on":{"type":"boolean"}},"required":["on"],"additionalProperties":false})";
static const char* kStateSchema = R"({"type":"object","properties":{"relay":{"type":"boolean"}}})";

// The demo device: relay1 with set_relay, button_pressed and state {relay}.
struct Rig {
  FakeTransport t;
  EdgeClient c{t};
  EdgeResource* relay = nullptr;
  int runs = 0;
  bool relayOn = false;
  std::vector<std::string> statuses;
  uint32_t handlerCost = 0;  // ms the handler "takes"
  long long seq = 0;         // the command seq the next command() uses (after ++)

  explicit Rig(bool declare = true) {
    c.onStatus([this](EdgeStatus s, const char* d) { statuses.push_back(std::string(edgeStatusName(s)) + ":" + d); });
    c.setFirmwareVersion("test-1.0");
    c.begin("are_ep_test_secret");
    if (!declare) return;
    relay = &c.device("relay1", "Living room switch");
    relay->command("set_relay", kRelaySchema, "undoable", [this](const EdgeArgs& args, EdgeResult& result) {
      ++runs;
      t.now += handlerCost;
      bool on = args.getBool("on");
      if (on != args.getBool("on", true)) {  // the default came back: not a boolean
        result.fail("on must be a boolean");
        return false;
      }
      relayOn = on;
      result.set("relay", relayOn);
      return true;
    });
    relay->event("button_pressed");
    relay->state(kStateSchema);
  }
  // Connect, open, receive welcome accepting relay1.
  void up(const char* accepted = R"({"relay1":["set_relay"]})") {
    c.loop();  // attempt
    t.open();
    c.loop();  // hello
    t.recv(std::string(R"({"v":2,"type":"welcome","epoch":1,"generation":1,"endpoint_id":"ep_test","accepted":)") + accepted +
           R"(,"pending":{}})");
    c.loop();
  }
  void advance(uint32_t ms, uint32_t step = 100) {
    for (uint32_t done = 0; done < ms; done += step) {
      t.now += step;
      c.loop();
    }
  }
  std::string command(const char* id, const char* args, const char* extra = "") {
    t.sent.clear();
    t.recv(std::string(R"({"v":2,"type":"command","epoch":1,"seq":)") + std::to_string(++seq) + R"(,"id":")" + id +
           R"(","resource":"relay1","command":"set_relay","args":)" + args + extra + "}");
    c.loop();
    return t.last();
  }
  size_t count(const char* type) {
    size_t n = 0;
    for (auto& s : t.sent)
      if (parse(s)["type"] == type) ++n;
    return n;
  }
};

// ---- 1. Connects with the key in the header; refused key backs off --------------------------------------------

TEST(connect_sends_bearer_key_in_header) {
  Rig r;
  r.c.loop();
  CHECK_EQ(r.t.connectCalls, 1);
  CHECK_EQ(r.t.auth, std::string("Bearer are_ep_test_secret"));
  CHECK_EQ(r.t.host, std::string("router.agentruntime.io"));
  CHECK_EQ(r.t.port, 443);
  CHECK_EQ(r.t.path, std::string("/v1/edge/connect"));
  CHECK(r.t.path.find("are_") == std::string::npos);
}

TEST(refused_key_backs_off_not_fast_retry) {
  Rig r;
  r.t.rnd = 0;  // lowest jitter
  r.c.loop();
  r.t.refuse(401);
  CHECK(r.statuses.back() == "unauthorized:401");
  r.advance(999, 1);
  CHECK_EQ(r.t.connectCalls, 1);  // nothing before 1 s
  r.advance(2, 1);
  CHECK_EQ(r.t.connectCalls, 2);
  r.t.refuse(401);
  r.advance(1999, 1);
  CHECK_EQ(r.t.connectCalls, 2);  // second wait is at least 2 s
  r.advance(2, 1);
  CHECK_EQ(r.t.connectCalls, 3);
  r.t.refuse(503);
  CHECK(r.statuses.back() == "unavailable:503");
  CHECK(r.c.retryDelayMs() >= 4000 && r.c.retryDelayMs() <= 8000);
}

// ---- 2. hello with a valid capability document -----------------------------------------------------------------

TEST(capability_document_shape) {
  Rig r;
  CHECK_EQ(r.c.capabilityDocument(),
           std::string(
               R"({"resources":[{"key":"relay1","resource_type":"device","name":"Living room switch","commands":{"set_relay":{"class":"undoable","input_schema":{"type":"object","properties":{"on":{"type":"boolean"}},"required":["on"],"additionalProperties":false}}},"events":{"button_pressed":{"payload_schema":{"type":"object"}}},"state_schema":{"type":"object","properties":{"relay":{"type":"boolean"}}}}]})"));
  CHECK_EQ(r.c.validate(), std::string(""));
}

TEST(hello_is_first_frame_with_fw_and_capabilities) {
  Rig r;
  r.c.loop();
  r.t.open();
  r.c.loop();
  CHECK_EQ(r.t.sent.size(), (size_t)1);
  JsonDocument h = parse(r.t.sent[0]);
  CHECK_EQ(h["v"].as<int>(), 2);
  CHECK_EQ(std::string(h["type"].as<const char*>()), std::string("hello"));
  CHECK_EQ(std::string(h["fw"].as<const char*>()), std::string("test-1.0"));
  std::string caps;
  serializeJson(h["capabilities"], caps);
  CHECK_EQ(caps, r.c.capabilityDocument());
  CHECK(!r.c.ready());
}

TEST(invalid_declarations_do_not_connect) {
  struct Case {
    const char* what;
    std::function<void(EdgeClient&)> declare;
  };
  auto ok = [](const EdgeArgs&, EdgeResult&) { return true; };
  std::vector<Case> cases = {
      {"bad resource key", [&](EdgeClient& c) { c.device("Relay1"); }},
      {"bad command name", [&](EdgeClient& c) { c.device("r").command("Set-Relay", "{}", "final", ok); }},
      {"bad class", [&](EdgeClient& c) { c.device("r").command("x", "{}", "maybe", ok); }},
      {"no handler", [&](EdgeClient& c) { c.device("r").command("x", "{}", "final", nullptr); }},
      {"schema not object", [&](EdgeClient& c) { c.device("r").command("x", "[1]", "final", ok); }},
      {"schema not JSON", [&](EdgeClient& c) { c.device("r").command("x", "{", "final", ok); }},
      {"remote $ref", [&](EdgeClient& c) { c.device("r").state(R"({"$ref":"https://x/y.json"})"); }},
      {"wrong $schema", [&](EdgeClient& c) { c.device("r").event("e", R"({"$schema":"http://json-schema.org/draft-07/schema#"})"); }},
      {"duplicate command", [&](EdgeClient& c) { c.device("r").command("x", "{}", "final", ok).command("x", "{}", "final", ok); }},
      {"33 commands", [&](EdgeClient& c) {
         auto& d = c.device("r");
         for (int i = 0; i < 33; ++i) d.command(("c" + std::to_string(i)).c_str(), "{}", "final", ok);
       }},
      {"33 resources", [&](EdgeClient& c) {
         for (int i = 0; i < 33; ++i) c.device(("r" + std::to_string(i)).c_str());
       }},
  };
  for (auto& k : cases) {
    FakeTransport t;
    EdgeClient c(t);
    c.begin("are_x");
    k.declare(c);
    c.loop();
    if (t.connectCalls != 0 || std::string(c.lastError()).empty() || !c.stopped())
      printf("    case: %s -> %s\n", k.what, c.lastError());
    CHECK_EQ(t.connectCalls, 0);
    CHECK(c.stopped());
  }
  // A missing class means final, the strictest.
  FakeTransport t;
  EdgeClient c(t);
  c.device("r").command("x", nullptr, nullptr, ok);
  CHECK(c.capabilityDocument().find(R"("class":"final")") != std::string::npos);
  CHECK_EQ(c.validate(), std::string(""));
}

// ---- 3. ping / pong ------------------------------------------------------------------------------------------

TEST(error_on_another_protocol_version_is_reported) {
  // A router on another protocol version refuses the hello with an error in its own version. The client cannot
  // speak to it, but says why instead of reconnecting in silence.
  Rig r;
  r.c.loop();
  r.t.open();
  r.c.loop();  // hello
  r.t.recv(R"({"v":3,"type":"welcome","epoch":1,"generation":1,"endpoint_id":"ep_test","accepted":{},"pending":{}})");
  CHECK(!r.c.ready());  // other frames of another version are still ignored
  r.t.recv(R"({"v":3,"type":"error","code":"unsupported_version","message":"v must be 3"})");
  CHECK_EQ(r.statuses.back(), std::string("server_error:unsupported_version"));
  CHECK(!r.c.ready());
}

TEST(ping_answered_with_pong) {
  Rig r;
  r.up();
  r.t.sent.clear();
  r.t.recv(R"({"v":2,"type":"ping"})");
  CHECK_EQ(r.t.last(), std::string(R"({"v":2,"type":"pong"})"));
  r.t.recv(R"({"v":2,"type":"ping","id":"p7"})");
  CHECK_EQ(r.t.last(), std::string(R"({"v":2,"type":"pong","id":"p7"})"));
  r.t.recv(R"({"v":1,"type":"ping"})");  // unknown version: ignored
  CHECK_EQ(r.t.sent.size(), (size_t)2);
}

TEST(pings_keep_the_connection_and_silence_drops_it) {
  // Compact protocol spec 5: the relay sends no pings. The client pings after H without a frame (H from the welcome,
  // 120 s by default); a pong keeps the connection; nothing for H + 30 s is a dead connection.
  Rig r;
  r.up();
  for (int i = 0; i < 30; ++i) {  // an hour: the client pings every 120 s and the server answers
    size_t before = r.t.sent.size();
    r.advance(120000, 1000);
    int pings = 0;
    for (size_t k = before; k < r.t.sent.size(); ++k)
      if (r.t.sent[k] == R"({"v":2,"type":"ping"})") ++pings;
    CHECK_EQ(pings, 1);
    r.t.recv(R"({"v":2,"type":"pong"})");
  }
  CHECK_EQ(r.t.connectCalls, 1);
  CHECK(r.c.ready());
  size_t sent = r.t.sent.size();
  r.advance(60000, 1000);  // no ping before H
  for (size_t k = sent; k < r.t.sent.size(); ++k) CHECK(r.t.sent[k] != R"({"v":2,"type":"ping"})");
  r.advance(91000, 1000);  // the ping at H goes unanswered; at H + 30 s the connection is dead
  CHECK(!r.c.ready());
  CHECK(r.t.connectCalls == 2 || r.c.retryDelayMs() <= 2000);
}

TEST(welcome_heartbeat_sets_the_ping_interval) {
  Rig r;
  r.c.setHeartbeat(45);
  r.c.loop();
  r.t.open();
  r.c.loop();
  JsonDocument h = parse(r.t.sent[0]);
  CHECK_EQ(h["heartbeat_s"].as<int>(), 45);
  CHECK(h["max_rx"].as<int>() > 0);
  r.t.recv(R"({"v":2,"type":"welcome","epoch":1,"generation":1,"endpoint_id":"ep_test","accepted":{"relay1":["set_relay"]},"heartbeat_s":45})");
  r.c.loop();
  CHECK_EQ((int)r.c.heartbeatS(), 45);
  size_t sent = r.t.sent.size();
  r.advance(44000, 1000);
  CHECK_EQ(r.t.sent.size(), sent);
  r.advance(2000, 1000);
  CHECK_EQ(r.t.last(), std::string(R"({"v":2,"type":"ping"})"));
}

static const EdgeFieldSpec kArgsOn[] = {{1, EdgeT_Bool, kEdgeFieldRequired, 0, "on"}};
static const EdgeFieldSpec kRelayField[] = {{1, EdgeT_Bool, 0, 0, "relay"}};
static const EdgeCommandSpec kProfileCommands[] = {{1, "set_relay", {kArgsOn, 1, 1}, {kRelayField, 1, 1}}};
static const EdgeResourceSpec kProfileResources[] = {{0, "relay1", kProfileCommands, 1, nullptr, 0, {kRelayField, 1, 1}}};

TEST(profile_replaces_capabilities_in_hello) {
  static const EdgeProfileRef prof{1042u, 3u, {0x92, 0x4d, 0x33, 0x60, 0x1f, 0xda, 0x95, 0x5e}, kProfileResources, 1};
  Rig r(false);
  r.c.useProfile(prof);
  CHECK(r.c.onCommand(0, 1, [](const EdgeArgs& a, EdgeResult& res) { return res.set(1, a.getBool(1)); }));
  r.c.loop();
  r.t.open();
  r.c.loop();
  JsonDocument h = parse(r.t.sent[0]);
  CHECK(h["capabilities"].isNull());
  CHECK_EQ(h["profile"]["number"].as<int>(), 1042);
  CHECK_EQ(h["profile"]["version"].as<int>(), 3);
  CHECK_EQ(h["profile"]["hash"].as<std::string>(), std::string("924d33601fda955e"));
  r.t.recv(R"({"v":2,"type":"welcome","epoch":1,"generation":1,"endpoint_id":"ep_test","accepted":{"relay1":["set_relay"]}})");
  r.c.loop();
  std::string a = r.command("cmd_p", R"({"on":true})");
  CHECK_EQ(a, std::string(R"({"v":2,"type":"ack","id":"cmd_p","status":"done","result":{"relay":true}})"));
}

// ---- 4. Commands: ack, dedup, ttl ----------------------------------------------------------------------------

TEST(refused_profile_waits_150_to_300_s_and_keeps_trying) {
  static const EdgeProfileRef prof{901u, 1u, {0, 0, 0, 0, 0, 0, 0, 0}};
  for (const char* code : {"unknown_profile", "profile_mismatch", "profile_not_allowed"}) {
    Rig r(false);
    r.c.useProfile(prof);
    r.c.loop();
    r.t.open();
    r.c.loop();  // hello
    r.t.recv(std::string(R"({"v":2,"type":"error","code":")") + code + R"(","message":"no"})");
    r.t.drop();  // the server closes after the refusal
    CHECK(std::find(r.statuses.begin(), r.statuses.end(), std::string("profile_refused:") + code) != r.statuses.end());
    CHECK(!r.c.stopped());
    int calls = r.t.connectCalls;
    r.advance(149000, 1000);
    CHECK_EQ(r.t.connectCalls, calls);  // not before 150 s (random 0: exactly 150 s)
    r.advance(2000, 1000);
    CHECK_EQ(r.t.connectCalls, calls + 1);
  }
  // The next refusal after a welcome is a normal error, and the next connection drop a normal backoff.
  Rig r;
  r.up();
  r.t.recv(R"({"v":2,"type":"error","code":"profile_mismatch"})");
  r.t.drop();
  int calls = r.t.connectCalls;
  r.advance(3000, 100);
  CHECK_EQ(r.t.connectCalls, calls + 1);
}

TEST(command_runs_and_acks_done_with_result) {
  Rig r;
  r.up();
  std::string a = r.command("cmd_1", R"({"on":true})", R"(,"ttl_ms":10000)");
  CHECK_EQ(a, std::string(R"({"v":2,"type":"ack","id":"cmd_1","status":"done","result":{"relay":true}})"));
  CHECK_EQ(r.runs, 1);
  CHECK(r.relayOn);
}

TEST(command_failure_acks_failed_with_error) {
  Rig r;
  r.up();
  std::string a = r.command("cmd_2", R"({"on":"yes"})");
  CHECK_EQ(a, std::string(R"({"v":2,"type":"ack","id":"cmd_2","status":"failed","error":"on must be a boolean"})"));
}

TEST(repeated_id_replays_answer_without_running) {
  Rig r;
  r.up();
  std::string first = r.command("cmd_dup", R"({"on":true})");
  std::string again = r.command("cmd_dup", R"({"on":false})");  // same id, even with other args
  JsonDocument a = parse(again);
  CHECK(a["replayed"].as<bool>());
  a.remove("replayed");
  std::string stripped;
  serializeJson(a, stripped);
  CHECK_EQ(stripped, first);
  CHECK_EQ(r.runs, 1);
  CHECK(r.relayOn);
}

TEST(dedup_window_is_32_ids_per_resource) {
  Rig r;
  r.up();
  r.command("a0", R"({"on":true})");
  for (int i = 1; i <= 31; ++i) r.command(("a" + std::to_string(i)).c_str(), R"({"on":true})");
  CHECK_EQ(r.runs, 32);
  r.command("a0", R"({"on":true})");  // still inside the window
  CHECK_EQ(r.runs, 32);
  r.command("a32", R"({"on":true})");  // pushes a0 out
  r.command("a0", R"({"on":true})");
  CHECK_EQ(r.runs, 34);
  // The window survives a reconnect.
  r.t.drop();
  r.advance(3000);
  r.t.open();
  r.c.loop();
  r.t.recv(R"({"v":2,"type":"welcome","epoch":1,"generation":1,"endpoint_id":"ep_test","accepted":{"relay1":["set_relay"]}})");
  r.command("a32", R"({"on":true})");
  CHECK_EQ(r.runs, 34);
}

TEST(expired_command_is_refused_and_not_run) {
  Rig r;
  r.up();
  std::string a = r.command("cmd_exp", R"({"on":true})", R"(,"ttl_ms":0)");
  // A refusal (section 2.3): an error frame naming the command, which definitely did not run.
  JsonDocument e = parse(a);
  CHECK(e["type"] == "error");
  CHECK(e["code"] == "expired");
  CHECK(e["id"] == "cmd_exp");
  CHECK_EQ(r.runs, 0);
}

TEST(missing_required_arg_is_refused_and_not_run) {
  Rig r;
  r.up();
  std::string a = r.command("cmd_req", R"({})");  // set_relay requires "on"
  JsonDocument e = parse(a);
  CHECK(e["type"] == "error");
  CHECK(e["code"] == "invalid_args");
  CHECK(e["id"] == "cmd_req");
  CHECK_EQ(r.runs, 0);
  a = r.command("cmd_noargs", "null");
  CHECK(parse(a)["code"] == "invalid_args");
  CHECK_EQ(r.runs, 0);
  a = r.command("cmd_ok", R"({"on":true})");
  CHECK(parse(a)["status"] == "done");
}

TEST(oversized_result_is_truncated_not_failed) {
  Rig r;
  r.relay->command("big", R"({"type":"object"})", "read_only", [](const EdgeArgs&, EdgeResult& result) {
    const size_t half = EdgeProtocol::kMaxFrameBytes / 2 + 500;  // one value holds at most 65535 bytes
    result.set("a", std::string(half, 'x').c_str());
    result.set("b", std::string(half, 'x').c_str());
    return true;
  });
  r.up(R"({"relay1":["big","set_relay"]})");
  r.t.sent.clear();
  r.t.recv(R"({"v":2,"type":"command","epoch":1,"seq":9,"id":"cmd_big","resource":"relay1","command":"big","args":{}})");
  r.c.loop();
  CHECK_EQ(r.t.last(), std::string(R"({"v":2,"type":"ack","id":"cmd_big","status":"done","result":null,"result_truncated":true})"));
  r.t.recv(R"({"v":2,"type":"command","epoch":1,"seq":9,"id":"cmd_big","resource":"relay1","command":"big","args":{}})");
  r.c.loop();
  JsonDocument again = parse(r.t.last());
  CHECK(again["replayed"] == true && again["result_truncated"] == true && again["result"].isNull());
}

TEST(queued_command_expires_while_waiting) {
  Rig r;
  r.up();
  r.handlerCost = 3000;  // the first command takes 3 s
  r.t.sent.clear();
  r.t.recv(R"({"v":2,"type":"command","epoch":1,"id":"q1","resource":"relay1","command":"set_relay","args":{"on":true},"ttl_ms":5000})");
  r.t.recv(R"({"v":2,"type":"command","epoch":1,"id":"q2","resource":"relay1","command":"set_relay","args":{"on":false},"ttl_ms":2000})");
  r.t.recv(R"({"v":2,"type":"command","epoch":1,"id":"q3","resource":"relay1","command":"set_relay","args":{"on":false},"ttl_ms":4000})");
  r.c.loop();
  CHECK_EQ(r.t.sent.size(), (size_t)3);
  CHECK_EQ(std::string(parse(r.t.sent[0])["status"].as<const char*>()), std::string("done"));
  CHECK_EQ(std::string(parse(r.t.sent[1])["code"].as<const char*>()), std::string("expired"));
  CHECK_EQ(std::string(parse(r.t.sent[2])["status"].as<const char*>()), std::string("done"));
  CHECK_EQ(r.runs, 2);
}

TEST(unknown_command_resource_and_bad_args) {
  Rig r;
  r.up();
  r.t.sent.clear();
  r.t.recv(R"({"v":2,"type":"command","epoch":1,"id":"u1","resource":"relay1","command":"explode","args":{}})");
  r.t.recv(R"({"v":2,"type":"command","epoch":1,"id":"u2","resource":"nope","command":"set_relay","args":{}})");
  r.t.recv(R"({"v":2,"type":"command","epoch":1,"id":"u3","resource":"relay1","command":"set_relay","args":[1]})");
  r.t.recv(R"({"v":2,"type":"command","epoch":1,"resource":"relay1","command":"set_relay","args":{}})");  // no id: no answer
  r.c.loop();
  CHECK_EQ(r.t.sent.size(), (size_t)3);
  CHECK_EQ(std::string(parse(r.t.sent[0])["error"].as<const char*>()), std::string("unknown_command"));
  CHECK_EQ(std::string(parse(r.t.sent[1])["error"].as<const char*>()), std::string("unknown_resource"));
  CHECK_EQ(std::string(parse(r.t.sent[2])["error"].as<const char*>()), std::string("invalid_args"));
  CHECK_EQ(r.runs, 0);
}

TEST(command_received_before_a_drop_runs_and_acks_after_the_next_welcome) {
  // The command came on the current session (its epoch is still the latest welcome's): it runs, and its ack waits
  // for the next welcome (section 8.5).
  Rig r;
  r.up();
  r.t.recv(R"({"v":2,"type":"command","epoch":1,"seq":1,"id":"d1","resource":"relay1","command":"set_relay","args":{"on":true}})");
  r.t.drop();  // before loop() ran it
  r.t.sent.clear();
  r.c.loop();
  CHECK_EQ(r.runs, 1);
  CHECK(r.t.sent.empty());
  r.advance(3000);
  r.t.open();
  r.c.loop();
  r.t.recv(R"({"v":2,"type":"welcome","epoch":2,"generation":1,"endpoint_id":"ep_test","accepted":{"relay1":["set_relay"]},"pending":{}})");
  CHECK_EQ(r.count("ack"), (size_t)1);
  CHECK(r.t.last().find("\"id\":\"d1\"") != std::string::npos);
  // A command of the old epoch that arrives after the new welcome is refused, never run.
  r.t.sent.clear();
  r.t.recv(R"({"v":2,"type":"command","epoch":1,"seq":2,"id":"d2","resource":"relay1","command":"set_relay","args":{"on":true}})");
  r.c.loop();
  CHECK_EQ(r.runs, 1);
  JsonDocument e = parse(r.t.last());
  CHECK(e["type"] == "error" && e["code"] == "stale_session" && e["id"] == "d2");
}

// ---- 5. Events with keys --------------------------------------------------------------------------------------

TEST(event_outcomes_offline_acceptance_and_declaration) {
  Rig r;
  CHECK(r.relay->emit("button_pressed") == EdgeEmit::BufferedVolatile);  // offline: kept in the RAM outbox
  r.up(R"({})");  // welcome accepted nothing
  EdgeEmit e = r.relay->emit("button_pressed");
  CHECK(e == EdgeEmit::NotAccepted && !e.ok());
  CHECK_EQ(std::string(r.c.lastError()), std::string("not_accepted"));
  Rig r2;
  r2.up();
  CHECK(r2.relay->emit("door_opened") == EdgeEmit::NotAccepted);
  CHECK_EQ(std::string(r2.c.lastError()), std::string("unknown_event"));
}

TEST(event_frame_carries_key_and_payload) {
  Rig r;
  r.up();
  r.t.sent.clear();
  EdgeFields<32> p;
  p.set("count", 42);
  CHECK(r.relay->emit("button_pressed", p, "press-42").ok());
  r.c.loop();  // records go out from loop()
  CHECK_EQ(r.t.last(),
           std::string(R"({"v":2,"type":"event","id":"1.1.1","resource":"relay1","event":"button_pressed","key":"press-42","payload":{"count":42},"age_ms":0,"replay":false})"));
  p.set("count", 43);
  CHECK(r.relay->emit("button_pressed", p, "press-43").ok());
  r.c.loop();
  CHECK(r.t.last().find(R"("id":"1.1.2","resource":"relay1","event":"button_pressed","key":"press-43","payload":{"count":43})") != std::string::npos);
}

TEST(event_ids_are_unique_and_keys_optional) {
  Rig r;
  r.up();
  r.t.sent.clear();
  for (int i = 0; i < 8; ++i) r.relay->emit("button_pressed");
  r.c.loop();
  std::vector<std::string> keys;
  for (auto& s : r.t.sent) {
    JsonDocument d = parse(s);
    CHECK(d["key"].isNull());
    keys.push_back(d["id"].as<const char*>());
  }
  CHECK_EQ(keys.size(), (size_t)8);
  for (size_t i = 0; i < keys.size(); ++i)
    for (size_t j = i + 1; j < keys.size(); ++j) CHECK(keys[i] != keys[j]);
  CHECK(!keys[0].empty());
}

// ---- 6. State ------------------------------------------------------------------------------------------------

TEST(state_sent_after_welcome_and_after_reconnect) {
  Rig r;
  EdgeFields<32> s;
  s.set("relay", false);
  CHECK(r.relay->report(s));  // before connecting: kept
  r.up();
  CHECK_EQ(r.count("state"), (size_t)1);
  JsonDocument st = parse(r.t.last());
  CHECK(st["type"] == "state" && st["resource"] == "relay1" && st["state"]["relay"] == false);
  CHECK_EQ(st["sseq"].as<int>(), 1);
  CHECK(st["age_ms"].is<uint32_t>());
  CHECK(st["history"].isNull());
  r.t.drop();
  r.t.sent.clear();
  r.advance(3000);
  r.t.open();
  r.c.loop();
  r.t.recv(R"({"v":2,"type":"welcome","epoch":1,"generation":1,"endpoint_id":"ep_test","accepted":{"relay1":["set_relay"]}})");
  r.c.loop();
  CHECK_EQ(r.count("state"), (size_t)1);
}

TEST(state_at_most_once_a_second_latest_wins) {
  Rig r;
  r.up();
  r.t.sent.clear();
  r.relay->report(JsonFields(R"({"relay":true})"));
  r.relay->report(JsonFields(R"({"relay":false})"));
  r.relay->report(JsonFields(R"({"relay":true})"));
  CHECK_EQ(r.count("state"), (size_t)1);
  r.advance(900);
  CHECK_EQ(r.count("state"), (size_t)1);
  r.advance(200);
  CHECK_EQ(r.count("state"), (size_t)2);
  JsonDocument st = parse(r.t.last());
  CHECK(st["state"]["relay"] == true);
  CHECK_EQ(st["sseq"].as<int>(), 2);  // ordering only, per boot
  r.advance(5000);
  CHECK_EQ(r.count("state"), (size_t)2);  // nothing new to send
}

// ---- 7. Reconnect with backoff and jitter; revoked stops ---------------------------------------------------------

TEST(backoff_bounds) {
  // n consecutive failures -> [cap/2, cap], cap = min(60 s, 2^(n+1) s), never below 1 s.
  uint32_t lo[] = {1000, 2000, 4000, 8000, 16000, 30000, 30000, 30000};
  uint32_t hi[] = {2000, 4000, 8000, 16000, 32000, 60000, 60000, 60000};
  for (uint8_t n = 0; n < 8; ++n) {
    CHECK_EQ(EdgeProtocol::backoffDelayMs(n, 0), lo[n]);
    CHECK_EQ(EdgeProtocol::backoffDelayMs(n, 0xFFFFFFFFu) >= lo[n], true);
    uint32_t mx = 0, mn = 0xFFFFFFFF;
    for (uint32_t k = 0; k < 20000; ++k) {
      uint32_t d = EdgeProtocol::backoffDelayMs(n, k * 2654435761u);
      mx = d > mx ? d : mx;
      mn = d < mn ? d : mn;
    }
    CHECK(mn >= lo[n] && mx <= hi[n]);
    CHECK(mx - mn > (hi[n] - lo[n]) * 9 / 10);  // jitter covers the range
  }
  CHECK(EdgeProtocol::backoffDelayMs(255, 12345) <= 60000);
}

TEST(reconnects_with_growing_delay_and_resets_after_welcome) {
  Rig r;
  r.t.rnd = 0xFFFFFFFFu;
  r.up();
  r.t.drop();
  CHECK(r.c.retryDelayMs() >= 1000 && r.c.retryDelayMs() <= 2000);
  r.advance(r.c.retryDelayMs(), 1);
  CHECK_EQ(r.t.connectCalls, 2);
  r.t.refuse(0);
  CHECK(r.c.retryDelayMs() >= 2000 && r.c.retryDelayMs() <= 4000);
  r.advance(r.c.retryDelayMs(), 1);
  r.t.refuse(0);
  CHECK(r.c.retryDelayMs() >= 4000 && r.c.retryDelayMs() <= 8000);
  for (int i = 0; i < 10; ++i) {
    r.advance(r.c.retryDelayMs(), 50);
    r.t.refuse(0);
    CHECK(r.c.retryDelayMs() <= 60000);
  }
  r.advance(r.c.retryDelayMs(), 50);
  r.t.open();
  r.c.loop();
  r.t.recv(R"({"v":2,"type":"welcome","epoch":1,"generation":1,"accepted":{"relay1":[]}})");
  CHECK_EQ(r.c.failures(), (uint8_t)0);
  r.t.drop();
  CHECK(r.c.retryDelayMs() <= 2000);
}

TEST(revoked_stops_until_key_changes) {
  Rig r;
  r.up();
  r.t.recv(R"({"v":2,"type":"close","reason":"revoked"})");
  CHECK(r.statuses.back() == "revoked:");
  CHECK(r.c.stopped());
  r.t.isOpen = false;
  r.advance(3600000, 1000);  // an hour
  CHECK_EQ(r.t.connectCalls, 1);
  r.c.setKey("are_ep_test_secret");  // same key: still stopped
  r.advance(120000, 1000);
  CHECK_EQ(r.t.connectCalls, 1);
  r.c.setKey("are_ep_test_new");
  r.c.loop();
  CHECK_EQ(r.t.connectCalls, 2);
  CHECK_EQ(r.t.auth, std::string("Bearer are_ep_test_new"));
}

TEST(rotated_and_replaced_wait_at_least_30s) {
  for (const char* reason : {"rotated", "replaced"}) {
    Rig r;
    r.up();
    r.t.recv(std::string(R"({"v":2,"type":"close","reason":")") + reason + "\"}");
    CHECK(r.c.retryDelayMs() >= 30000 && r.c.retryDelayMs() <= 60000);
    CHECK(!r.c.stopped());
  }
  Rig s;
  s.up();
  s.t.recv(R"({"v":2,"type":"close","reason":"server_shutdown"})");
  CHECK(s.c.retryDelayMs() >= 1000 && s.c.retryDelayMs() <= 2000);
}

TEST(handshake_and_welcome_timeouts) {
  Rig r;
  r.c.loop();  // attempt, never opens
  r.advance(31000, 1000);
  CHECK(r.t.connectCalls >= 1 && r.c.retryDelayMs() > 0);
  CHECK(r.statuses.back().rfind("disconnected", 0) == 0 || r.statuses.back().rfind("connecting", 0) == 0);
  Rig w;
  w.c.loop();
  w.t.open();
  w.c.loop();  // hello, no welcome
  w.advance(31000, 1000);
  CHECK(w.t.connectCalls >= 2 || w.c.retryDelayMs() > 0);
  CHECK(!w.c.ready());
}

// ---- 8. Limits ------------------------------------------------------------------------------------------------

// Acks every record sent so far (the relay's event_ack after Events).
static void ackAll(Rig& r) {
  std::string ids;
  for (auto& f : r.t.sent) {
    JsonDocument d = parse(f);
    if (d["id"].is<const char*>() && (d["type"] == "event" || d["type"] == "events_dropped" || d["history"] == true))
      ids += std::string(ids.empty() ? "" : ",") + "\"" + d["id"].as<const char*>() + "\"";
  }
  r.t.recv(R"({"v":2,"type":"event_ack","ids":[)" + ids + "]}");
}

TEST(event_burst_50_then_10_per_second_with_a_window_of_8) {
  Rig r;
  r.c.setOutboxCapacity(128, 64 * 1024);
  r.c.begin("are_ep_test_secret");
  r.up();
  r.t.sent.clear();
  for (int i = 0; i < 100; ++i) CHECK(r.relay->emit("button_pressed").ok());
  r.c.loop();
  CHECK_EQ(r.count("event"), (size_t)8);  // the window: 8 unacked in flight
  r.c.loop();
  CHECK_EQ(r.count("event"), (size_t)8);
  size_t total = 0;
  for (int i = 0; i < 20; ++i) {  // acks come at once: the bucket's burst of 50 decides
    ackAll(r);
    total += r.count("event");
    r.t.sent.clear();
    r.c.loop();
  }
  total += r.count("event");
  CHECK_EQ(total, (size_t)50);
  r.t.sent.clear();
  for (int i = 0; i < 10; ++i) {  // one second later: 10 more
    r.t.now += 100;
    ackAll(r);
    r.t.sent.clear();
    r.c.loop();
    total += r.count("event");
  }
  CHECK_EQ(total, (size_t)60);
}

TEST(frames_over_the_cap_are_refused) {
  // The cap is 64 KB, or EDGE_MAX_FRAME_BYTES (16 KB on RP2040, 8 KB on ESP8266); the host tests run with all three.
  const size_t half = EdgeProtocol::kMaxFrameBytes / 2 + 500;  // one value holds at most 65535 bytes
  Rig r;
  r.up();
  r.t.sent.clear();
  std::string big(half, 'x');
  static EdgeFields<80 * 1024> p;
  p.set("a", big.c_str());
  p.set("b", big.c_str());
  CHECK(r.relay->emit("button_pressed", p, "big") == EdgeEmit::RejectedSize);
  CHECK_EQ(std::string(r.c.lastError()), std::string("rejected_size"));
  CHECK(!r.relay->report(p));
  r.c.loop();
  CHECK(r.t.sent.empty());
  // A large record fits while connected (RAM outbox bytes permitting); offline only 1 KB.
  EdgeFields<9 * 1024> small;
  small.set("a", std::string(std::min<size_t>(8 * 1024, EdgeProtocol::kMaxFrameBytes / 2), 'x').c_str());
  CHECK(r.relay->emit("button_pressed", small, "fits") == EdgeEmit::BufferedVolatile);
  r.c.loop();
  CHECK_EQ(r.count("event"), (size_t)1);
  r.t.sent.clear();
  // Inbound frames over the cap are ignored.
  std::string cmd = R"({"v":2,"type":"command","epoch":1,"id":"big","resource":"relay1","command":"set_relay","args":{"on":true,"p1":")" +
                    std::string(half, 'y') + R"(","p2":")" + std::string(half, 'y') + "\"}}";
  r.t.recv(cmd);
  r.c.loop();
  CHECK(r.t.sent.empty());
  CHECK_EQ(r.runs, 0);
}

TEST(hello_over_the_frame_cap_does_not_connect) {
  FakeTransport t;
  EdgeClient c(t);
  c.begin("are_x");
  auto ok = [](const EdgeArgs&, EdgeResult&) { return true; };
  // Schemas of about 12 KB each (under the 16 KB schema limit) until the hello is over the cap.
  std::string desc(12 * 1024, 'd');
  std::string schema = R"({"type":"object","description":")" + desc + "\"}";
  auto& d = c.device("big");
  for (size_t i = 0; i * 12 * 1024 < EdgeProtocol::kMaxFrameBytes + 1024 && i < 32; ++i)
    d.command(("c" + std::to_string(i)).c_str(), schema.c_str(), "final", ok);
  c.loop();
  CHECK_EQ(t.connectCalls, 0);
  CHECK(c.stopped());
  std::string want = "hello frame would be over " + std::to_string(EdgeProtocol::kMaxFrameBytes / 1024) + " KB";
  CHECK(std::string(c.lastError()).find(want) == 0);
}

TEST(json_nesting_limit_is_32) {
  Rig r;
  r.up();
  auto nested = [](int depth) {
    std::string s;
    for (int i = 0; i < depth; ++i) s += "{\"a\":";
    s += "1";
    for (int i = 0; i < depth; ++i) s += "}";
    return s;
  };
  // frame object (1) + args (1) + "on" sibling + 29 nested = 31 levels: accepted.
  r.command("n1", (std::string(R"({"on":true,"x":)") + nested(29) + "}").c_str());
  CHECK_EQ(r.runs, 1);
  r.command("n2", (std::string(R"({"on":true,"x":)") + nested(40) + "}").c_str());
  CHECK_EQ(r.runs, 1);  // too deep: not parsed, not run
}

TEST(welcome_lists_accepted_and_pending) {
  Rig r;
  r.up(R"({"relay1":["set_relay"]})");
  CHECK(r.c.accepted("relay1"));
  CHECK(r.c.accepted("relay1", "set_relay"));
  CHECK(!r.c.accepted("relay1", "other"));
  r.t.recv(R"({"v":2,"type":"welcome","epoch":1,"generation":1,"endpoint_id":"ep_test","accepted":{"relay1":[]},"pending":{"relay1":["set_relay"]}})");
  CHECK(!r.c.accepted("relay1", "set_relay"));
  CHECK(r.c.pending("relay1", "set_relay"));
  CHECK_EQ(std::string(r.c.endpointId()), std::string("ep_test"));
}

// ---- Phase 3: desired state and welcome.recheck -------------------------------------------------------------

static void reconnectWith(Rig& r, const char* welcomeExtra) {
  r.t.drop();
  r.advance(3000);
  r.t.open();
  r.c.loop();
  r.t.sent.clear();
  r.t.recv(std::string(R"({"v":2,"type":"welcome","epoch":1,"generation":1,"endpoint_id":"ep_test","accepted":{"relay1":["set_relay"]},"pending":{})") +
           welcomeExtra + "}");
  r.c.loop();
}

TEST(desired_is_applied_then_reported) {
  Rig r;
  std::vector<std::string> seen;
  r.relay->onDesired([&](const EdgeArgs& desired, EdgeResult& state) {
    seen.push_back(jsonOf(desired));
    r.relayOn = desired.getBool("relay");
    state.set("relay", r.relayOn);  // the device's own reading
    return true;
  });
  r.up();
  r.t.sent.clear();
  r.t.recv(R"({"v":2,"type":"desired","resource":"relay1","state":{"relay":true}})");
  CHECK(seen.empty());  // not inside the transport callback
  r.c.loop();
  CHECK_EQ(seen.size(), (size_t)1);
  CHECK(r.relayOn);
  CHECK_EQ(r.count("state"), (size_t)1);
  CHECK(parse(r.t.last())["state"] == parse(R"({"relay":true})"));
  r.c.loop();
  CHECK_EQ(seen.size(), (size_t)1);  // applied once
}

TEST(desired_merges_into_last_state_when_handler_fills_nothing) {
  Rig r;
  int calls = 0;
  r.relay->onDesired([&](const EdgeArgs& desired, EdgeResult&) {
    ++calls;
    r.relayOn = desired.getBool("relay");
    return true;
  });
  r.relay->report(JsonFields(R"({"relay":false,"uptime":5})"));
  r.up();
  r.advance(1100);
  r.t.sent.clear();
  r.t.recv(R"({"v":2,"type":"desired","resource":"relay1","state":{"relay":true}})");
  r.c.loop();
  CHECK_EQ(calls, 1);
  CHECK(parse(r.t.last())["state"] == parse(R"({"relay":true,"uptime":5})"));
}

TEST(desired_not_applied_reports_the_real_state) {
  Rig r;
  r.relay->onDesired([&](const EdgeArgs&, EdgeResult& state) {
    state.set("relay", false);  // stuck relay
    return false;
  });
  r.up();
  r.t.sent.clear();
  r.t.recv(R"({"v":2,"type":"desired","resource":"relay1","state":{"relay":true}})");
  r.c.loop();
  CHECK(parse(r.t.last())["state"] == parse(R"({"relay":false})"));

  Rig q;
  q.relay->onDesired([&](const EdgeArgs&, EdgeResult&) { return false; });
  q.up();
  q.t.sent.clear();
  q.t.recv(R"({"v":2,"type":"desired","resource":"relay1","state":{"relay":true}})");
  q.c.loop();
  CHECK_EQ(q.count("state"), (size_t)0);  // failed and nothing to report
}

TEST(desired_latest_wins_and_bad_frames_are_ignored) {
  Rig r;
  std::vector<std::string> seen;
  r.relay->onDesired([&](const EdgeArgs& desired, EdgeResult&) {
    seen.push_back(jsonOf(desired));
    return true;
  });
  r.up();
  r.t.sent.clear();
  r.t.recv(R"({"v":2,"type":"desired","resource":"relay1","state":{"relay":false}})");
  r.t.recv(R"({"v":2,"type":"desired","resource":"relay1","state":{"relay":true}})");
  r.t.recv(R"({"v":2,"type":"desired","resource":"nope","state":{"relay":true}})");
  r.t.recv(R"({"v":2,"type":"desired","resource":"relay1","state":[1]})");
  r.t.recv(R"({"v":2,"type":"desired","resource":"relay1"})");
  r.c.loop();
  CHECK_EQ(seen.size(), (size_t)1);
  CHECK_EQ(seen.empty() ? std::string() : seen[0], std::string(R"({"relay":true})"));
  CHECK_EQ(r.count("error"), (size_t)0);  // nothing is answered

  Rig n;  // no handler: ignored, nothing reported
  n.up();
  n.t.sent.clear();
  n.t.recv(R"({"v":2,"type":"desired","resource":"relay1","state":{"relay":true}})");
  n.c.loop();
  CHECK_EQ(n.t.sent.size(), (size_t)0);
}

TEST(desired_after_reconnect_is_applied_again) {
  Rig r;
  int calls = 0;
  r.relay->onDesired([&](const EdgeArgs&, EdgeResult&) { return ++calls, true; });
  r.up();
  r.t.recv(R"({"v":2,"type":"desired","resource":"relay1","state":{"relay":true}})");
  r.c.loop();
  reconnectWith(r, "");
  r.t.recv(R"({"v":2,"type":"desired","resource":"relay1","state":{"relay":true}})");
  r.c.loop();
  CHECK_EQ(calls, 2);
}

static std::string item(const char* id, long long seq, int gen, int boot, const char* tracking = "volatile") {
  return std::string(R"({"id":")") + id + R"(","seq":)" + std::to_string(seq) + R"(,"generation":)" + std::to_string(gen) +
         R"(,"boot":)" + std::to_string(boot) + R"(,"tracking":")" + tracking + R"("})";
}

TEST(recheck_answers_every_item_with_an_outcome) {
  Rig r;
  r.up();
  r.command("cmd_ran", R"({"on":true})");  // seq 1
  r.command("cmd_bad", R"({"on":"x"})");   // seq 2
  CHECK_EQ(r.runs, 2);
  uint32_t boot = r.c.boot();
  reconnectWith(r, (R"(,"recheck":[)" + item("cmd_ran", 1, 1, boot) + "," + item("cmd_lost", 9, 1, boot) + "," +
                    item("cmd_bad", 2, 1, boot) + "," + item("cmd_gap", 2, 1, boot) + "," + item("cmd_old_boot", 9, 1, boot + 7) +
                    "," + item("cmd_old_gen", 1, 7, boot) + "]")
                       .c_str());
  std::vector<JsonDocument> out;
  for (auto& f : r.t.sent)
    if (parse(f)["type"] == "outcome") out.push_back(parse(f));
  CHECK_EQ(out.size(), (size_t)6);
  if (out.size() == 6) {
    CHECK(out[0]["id"] == "cmd_ran" && out[0]["status"] == "done" && out[0]["result"]["relay"] == true);
    CHECK_EQ(out[0]["seq"].as<int>(), 1);
    CHECK(out[1]["status"] == "not_executed");  // this boot, seq above every seq seen: never arrived
    CHECK(out[2]["status"] == "failed" && out[2]["error"] == "on must be a boolean");
    CHECK(out[3]["status"] == "forgotten");  // not remembered, and not provably unseen
    CHECK(out[4]["status"] == "forgotten");  // another boot
    CHECK(out[5]["status"] == "forgotten");  // another generation
  }
  CHECK_EQ(r.runs, 2);  // nothing ran again
  CHECK_EQ(r.c.rechecksAnswered(), 6u);
}

TEST(recheck_forgets_ids_beyond_the_window) {
  Rig r;
  r.up();
  r.command("cmd_old", R"({"on":true})");
  for (int i = 0; i < 32; ++i) r.command(("cmd_" + std::to_string(i)).c_str(), R"({"on":true})");
  uint32_t boot = r.c.boot();
  reconnectWith(r, (R"(,"recheck":[)" + item("cmd_old", 1, 1, boot) + "," + item("cmd_31", 33, 1, boot) + "]").c_str());
  CHECK_EQ(r.count("outcome"), (size_t)2);
  CHECK(r.t.sent.size() > 1 && parse(r.t.sent[0])["status"] == "forgotten" && parse(r.t.sent[1])["status"] == "done");
}

// ---- Provisioning (Phase 5 part B) and the key store ------------------------------------------------------------

// A scripted HTTPS client: answers in order; an empty script answers "no answer".
struct FakeHttp : public EdgeHttpClient {
  struct Answer {
    bool ok;
    int status;
    std::string body;
  };
  std::vector<Answer> script;
  struct Call {
    std::string host, path, auth, body;
    uint16_t port;
  };
  std::vector<Call> calls;
  bool postJson(const char* host, uint16_t port, const char* path, const char* authorization, const char* body,
                int& status, std::string& response) override {
    calls.push_back({host, path, authorization, body, port});
    if (script.empty()) return false;
    Answer a = script.front();
    script.erase(script.begin());
    if (!a.ok) return false;
    status = a.status;
    response = a.body;
    return true;
  }
};

static const char* kProvKey = "arp_pk_0123456789abcdef0123_00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff";
static const char* kIssued = R"({"endpoint_id":"ep_prov","key":"are_ep_prov_secret","status":"active","name":"pump-AA:BB"})";

struct ProvRig {
  FakeTransport t;
  FakeHttp http;
  EdgeMemoryKeyStore store;
  EdgeClient c{t};
  std::vector<std::string> statuses;
  ProvRig() {
    c.onStatus([this](EdgeStatus s, const char* d) { statuses.push_back(std::string(edgeStatusName(s)) + ":" + d); });
    c.setFirmwareVersion("pump-1.0");
    c.device("relay1", "Pump").event("tick");
  }
  bool begin(const char* key = kProvKey, const char* hw = "AA:BB:CC:DD:EE:01") {
    return c.beginProvisioned(key, hw, store, http, "router.test", 443);
  }
  bool saw(const std::string& st) const {
    for (auto& s : statuses)
      if (s == st) return true;
    return false;
  }
};

TEST(provision_trades_the_key_once_stores_it_then_connects) {
  ProvRig r;
  r.http.script.push_back({true, 201, kIssued});
  CHECK(r.begin());
  r.c.loop();
  CHECK_EQ(r.http.calls.size(), (size_t)1);
  auto& call = r.http.calls[0];
  CHECK_EQ(call.host, std::string("router.test"));
  CHECK_EQ(call.path, std::string("/v1/edge/provision"));
  CHECK_EQ(call.auth, std::string("Bearer ") + kProvKey);
  JsonDocument body = parse(call.body);
  CHECK_EQ(std::string(body["hardware_id"].as<const char*>()), std::string("AA:BB:CC:DD:EE:01"));
  CHECK_EQ(std::string(body["fw"].as<const char*>()), std::string("pump-1.0"));
  CHECK(std::string(body["lib"].as<const char*>()).rfind("edge-arduino/", 0) == 0);
  std::string stored;
  CHECK(r.store.load(EdgeKeyStore::Current, stored));
  CHECK_EQ(stored, std::string("are_ep_prov_secret"));
  CHECK(r.saw("provisioned:ep_prov"));
  CHECK_EQ(r.t.connectCalls, 0);
  r.c.loop();  // connect at once with the new key
  CHECK_EQ(r.t.connectCalls, 1);
  CHECK_EQ(r.t.auth, std::string("Bearer are_ep_prov_secret"));
  CHECK_EQ(r.t.path, std::string("/v1/edge/connect"));
  // The provisioning key never goes on the WebSocket.
  CHECK(r.t.auth.find("arp_") == std::string::npos);
  r.t.open();
  r.c.loop();
  for (auto& f : r.t.sent) CHECK(f.find("arp_") == std::string::npos);
  CHECK_EQ(r.http.calls.size(), (size_t)1);
}

TEST(stored_key_is_used_and_survives_a_restart) {
  EdgeMemoryKeyStore store;  // stands in for NVS across two boots
  {
    ProvRig r;
    r.http.script.push_back({true, 201, kIssued});
    CHECK(r.c.beginProvisioned(kProvKey, "AA:BB", store, r.http, "router.test", 443));
    r.c.loop();
    CHECK_EQ(r.http.calls.size(), (size_t)1);
  }
  ProvRig boot2;
  CHECK(boot2.c.beginProvisioned(kProvKey, "AA:BB", store, boot2.http, "router.test", 443));
  boot2.c.loop();
  CHECK_EQ(boot2.http.calls.size(), (size_t)0);  // no second provision
  CHECK_EQ(boot2.t.connectCalls, 1);
  CHECK_EQ(boot2.t.auth, std::string("Bearer are_ep_prov_secret"));
  CHECK(boot2.c.hasKey());
}

TEST(provision_refusal_waits_minutes_and_does_not_connect) {
  ProvRig r;
  r.http.script.push_back({true, 409, R"({"error":"already_provisioned","message":"..."})"});
  r.begin();
  r.c.loop();
  CHECK(r.saw("provisioning_refused:already_provisioned"));
  CHECK_EQ(std::string(r.c.lastError()), std::string("already_provisioned"));
  CHECK(r.c.retryDelayMs() >= EdgeProtocol::kProvisionRefusedRetryMs / 2);
  CHECK(r.c.retryDelayMs() <= EdgeProtocol::kProvisionRefusedRetryMs);
  r.t.now += r.c.retryDelayMs() - 1;
  r.c.loop();
  CHECK_EQ(r.http.calls.size(), (size_t)1);
  CHECK_EQ(r.t.connectCalls, 0);
  // Every definite refusal keeps its code.
  r.http.script.push_back({true, 401, R"({"error":"invalid_provisioning_key"})"});
  r.t.now += 1;
  r.c.loop();
  CHECK_EQ(r.http.calls.size(), (size_t)2);
  CHECK(r.saw("provisioning_refused:invalid_provisioning_key"));
  r.http.script.push_back({true, 403, ""});
  r.t.now += r.c.retryDelayMs();
  r.c.loop();
  CHECK(r.saw("provisioning_refused:http_403"));
  CHECK_EQ(r.t.connectCalls, 0);
}

TEST(provision_outage_backs_off_like_connect) {
  ProvRig r;
  r.t.rnd = 0;
  r.begin();
  r.c.loop();  // no answer at all
  CHECK(r.saw("unavailable:provision"));
  CHECK(r.c.retryDelayMs() >= 1000 && r.c.retryDelayMs() <= 2000);
  r.http.script.push_back({true, 503, R"({"error":"unavailable"})"});
  r.t.now += r.c.retryDelayMs();
  r.c.loop();
  CHECK_EQ(r.http.calls.size(), (size_t)2);
  CHECK(r.c.retryDelayMs() >= 2000 && r.c.retryDelayMs() <= 4000);
  r.http.script.push_back({true, 429, R"({"error":"rate_limited"})"});
  r.t.now += r.c.retryDelayMs();
  r.c.loop();
  CHECK(r.c.retryDelayMs() >= EdgeProtocol::kProvisionRateLimitedMs);
  r.http.script.push_back({true, 200, R"({"endpoint_id":"ep_prov"})"});  // no key: not accepted
  r.t.now += r.c.retryDelayMs();
  r.c.loop();
  std::string k;
  CHECK(!r.store.load(EdgeKeyStore::Current, k));
  r.http.script.push_back({true, 201, kIssued});
  r.t.now += r.c.retryDelayMs();
  r.c.loop();
  CHECK(r.store.load(EdgeKeyStore::Current, k));
  CHECK_EQ(r.t.connectCalls, 0);
  r.c.loop();
  CHECK_EQ(r.t.connectCalls, 1);
}

TEST(key_that_cannot_be_stored_is_not_used) {
  ProvRig r;
  r.store.failSaves = true;
  r.http.script.push_back({true, 201, kIssued});
  r.begin();
  r.c.loop();
  CHECK(r.saw("provisioning_refused:key_store_failed"));
  r.c.loop();
  CHECK_EQ(r.t.connectCalls, 0);  // never connects with a key it could lose
  // The platform re-issues a key for a board that never connected; the next try stores it.
  r.store.failSaves = false;
  r.http.script.push_back({true, 200, R"({"endpoint_id":"ep_prov","key":"are_ep_prov_second","status":"active"})"});
  r.t.now += r.c.retryDelayMs();
  r.c.loop();
  r.c.loop();
  CHECK_EQ(r.t.auth, std::string("Bearer are_ep_prov_second"));
}

TEST(enrollment_pending_until_the_first_welcome) {
  ProvRig r;
  r.http.script.push_back({true, 201, R"({"endpoint_id":"ep_prov","key":"are_ep_prov_secret","status":"pending"})"});
  r.begin();
  r.c.loop();
  CHECK(r.c.enrollmentPending());
  CHECK(r.saw("enrollment_pending:"));
  r.c.loop();               // connect
  r.statuses.clear();
  r.t.refuse(503);          // the router refuses an endpoint that waits for approval
  CHECK(r.saw("enrollment_pending:503"));
  CHECK(!r.saw("unavailable:503"));
  r.t.now += r.c.retryDelayMs();
  r.c.loop();
  r.t.refuse(403);
  CHECK(r.saw("enrollment_pending:403"));
  r.t.now += r.c.retryDelayMs();
  r.c.loop();               // approved meanwhile
  r.t.open();
  r.c.loop();
  r.t.recv(R"({"v":2,"type":"welcome","epoch":1,"generation":1,"endpoint_id":"ep_prov","accepted":{"relay1":[]},"pending":{}})");
  r.c.loop();
  CHECK(r.c.ready());
  CHECK(!r.c.enrollmentPending());
  r.statuses.clear();
  r.t.drop();
  r.t.now += r.c.retryDelayMs();
  r.c.loop();
  r.t.refuse(503);
  CHECK(r.saw("unavailable:503"));
}

TEST(bad_provisioning_input_stops_without_a_request) {
  ProvRig a;
  CHECK(!a.begin("are_ep_x_not_a_provisioning_key"));
  a.c.loop();
  CHECK(a.c.stopped());
  CHECK_EQ(a.http.calls.size(), (size_t)0);
  CHECK(a.saw("provisioning_refused:invalid_provisioning_key"));
  ProvRig b;
  CHECK(!b.begin(kProvKey, "has space"));
  CHECK(b.c.stopped());
  CHECK(b.saw("provisioning_refused:invalid_hardware_id"));
  ProvRig c;
  CHECK(!c.begin(kProvKey, ""));
  ProvRig d;
  std::string longId(65, 'a');
  CHECK(!d.begin(kProvKey, longId.c_str()));
  ProvRig e;
  std::string maxId(64, 'a');
  CHECK(e.begin(kProvKey, maxId.c_str()));
}

TEST(set_key_is_stored_and_forget_provisions_again) {
  ProvRig r;
  r.http.script.push_back({true, 201, kIssued});
  r.begin();
  r.c.loop();
  r.c.setKey("are_ep_prov_rotated");
  std::string k;
  CHECK(r.store.load(EdgeKeyStore::Current, k));
  CHECK_EQ(k, std::string("are_ep_prov_rotated"));
  CHECK(r.c.forgetStoredKey());
  CHECK(!r.store.load(EdgeKeyStore::Current, k));
  ProvRig boot2;
  boot2.http.script.push_back({true, 409, R"({"error":"already_provisioned"})"});
  boot2.c.beginProvisioned(kProvKey, "AA:BB", r.store, boot2.http, "router.test", 443);
  boot2.c.loop();
  CHECK_EQ(boot2.http.calls.size(), (size_t)1);
  // A stored key that is not an endpoint key is ignored.
  EdgeMemoryKeyStore odd;
  odd.save(EdgeKeyStore::Current, "garbage");
  ProvRig boot3;
  boot3.c.beginProvisioned(kProvKey, "AA:BB", odd, boot3.http, "router.test", 443);
  boot3.c.loop();
  CHECK_EQ(boot3.http.calls.size(), (size_t)1);
}

TEST(memory_key_store_slots) {
  EdgeMemoryKeyStore s;
  std::string k;
  CHECK(!s.load(EdgeKeyStore::Current, k));
  CHECK(s.save(EdgeKeyStore::Current, "are_a"));
  CHECK(s.save(EdgeKeyStore::Next, "are_b"));
  CHECK(s.load(EdgeKeyStore::Current, k) && k == "are_a");
  CHECK(s.load(EdgeKeyStore::Next, k) && k == "are_b");
  CHECK(!s.save(EdgeKeyStore::Current, ""));
  CHECK(s.erase(EdgeKeyStore::Next));
  CHECK(!s.load(EdgeKeyStore::Next, k));
  CHECK(s.load(EdgeKeyStore::Current, k) && k == "are_a");
}

// ---- Key rotation (Phase 5 part D) -------------------------------------------------------------------------------

static const char* kWelcomeProv = R"({"v":2,"type":"welcome","epoch":1,"generation":1,"endpoint_id":"ep_prov","accepted":{"relay1":[]},"pending":{}})";
static const char* kNewKey = "are_ep_prov_rotated";

// Boot a provisioned board whose store already holds are_ep_prov_secret, connect and get the welcome.
struct RotRig : ProvRig {
  explicit RotRig(EdgeMemoryKeyStore* shared = nullptr) {
    if (shared) store = *shared;
  }
  void up() {
    begin();
    c.loop();  // connect
    t.open();
    c.loop();  // hello
    t.recv(kWelcomeProv);
    c.loop();
  }
  std::string slot(EdgeKeyStore::Slot s) {
    std::string k;
    return store.load(s, k) ? k : "";
  }
  void rekey(const char* id = "rk_1", const char* key = kNewKey) {
    t.sent.clear();
    t.recv(std::string(R"({"v":2,"type":"rekey","id":")") + id + R"(","key":")" + key + R"("})");
  }
};

TEST(hello_announces_rekey_only_with_a_key_store) {
  RotRig r;
  r.store.save(EdgeKeyStore::Current, "are_ep_prov_secret");
  r.begin();
  r.c.loop();
  r.t.open();
  r.c.loop();
  JsonDocument h = parse(r.t.sent[0]);
  CHECK_EQ(std::string(h["device"]["hardware_id"].as<const char*>()), std::string("AA:BB:CC:DD:EE:01"));
  CHECK(std::string(h["device"]["lib"].as<const char*>()).rfind("edge-arduino/", 0) == 0);
  CHECK_EQ(std::string(h["device"]["features"][0].as<const char*>()), std::string("rekey"));
  CHECK(r.c.rotatesKeys());
  Rig plain;  // begin(key) without a store
  plain.c.loop();
  plain.t.open();
  plain.c.loop();
  JsonDocument p = parse(plain.t.sent[0]);
  CHECK_EQ(p["device"]["features"].size(), (size_t)0);
  CHECK(!plain.c.rotatesKeys());
}

TEST(rekey_stores_next_acks_and_reconnects_at_once_with_the_new_key) {
  RotRig r;
  r.store.save(EdgeKeyStore::Current, "are_ep_prov_secret");
  r.up();
  CHECK(r.c.ready());
  r.rekey();
  CHECK_EQ(r.slot(EdgeKeyStore::Next), std::string(kNewKey));
  CHECK_EQ(r.slot(EdgeKeyStore::Current), std::string("are_ep_prov_secret"));
  JsonDocument a = parse(r.t.last());
  CHECK_EQ(std::string(a["type"].as<const char*>()), std::string("rekey_ack"));
  CHECK_EQ(std::string(a["id"].as<const char*>()), std::string("rk_1"));
  CHECK(r.t.last().find(kNewKey) == std::string::npos);  // the key never goes back
  r.t.recv(R"({"v":2,"type":"close","reason":"rekey"})");
  CHECK_EQ(r.c.retryDelayMs(), 0u);  // no 30 s wait, no backoff
  r.c.loop();
  CHECK_EQ(r.t.connectCalls, 2);
  CHECK_EQ(r.t.auth, std::string("Bearer ") + kNewKey);
  r.t.open();
  r.c.loop();
  r.statuses.clear();
  r.t.recv(kWelcomeProv);
  r.c.loop();
  // Confirmed: the new key is current, the next slot is empty.
  CHECK_EQ(r.slot(EdgeKeyStore::Current), std::string(kNewKey));
  CHECK_EQ(r.slot(EdgeKeyStore::Next), std::string(""));
  CHECK(r.saw("key_rotated:"));
}

TEST(rekey_not_stored_is_not_acked) {
  RotRig r;
  r.store.save(EdgeKeyStore::Current, "are_ep_prov_secret");
  r.up();
  r.store.failSaves = true;
  r.rekey();
  CHECK_EQ(r.t.sent.size(), (size_t)0);
  CHECK_EQ(r.slot(EdgeKeyStore::Next), std::string(""));
  r.store.failSaves = false;
  // Not a key of this endpoint, the same key, or no id: ignored.
  r.rekey("rk_2", "are_ep_other_x");
  r.rekey("rk_3", "are_ep_prov_secret");
  r.rekey("", kNewKey);
  CHECK_EQ(r.t.sent.size(), (size_t)0);
  CHECK_EQ(r.slot(EdgeKeyStore::Next), std::string(""));
  // A close "rekey" without a stored key is an ordinary close (backoff).
  r.t.recv(R"({"v":2,"type":"close","reason":"rekey"})");
  CHECK(r.c.retryDelayMs() >= 1000);
}

TEST(power_loss_between_next_write_and_ack_still_connects) {
  EdgeMemoryKeyStore nvs;
  nvs.save(EdgeKeyStore::Current, "are_ep_prov_secret");
  {
    RotRig r(&nvs);
    r.up();
    r.store.failSaves = false;
    // The next key is written, then power is lost before the ack leaves the board.
    r.store.save(EdgeKeyStore::Next, kNewKey);
    nvs = r.store;
  }
  // Boot 2, case A: the platform kept the new key (it promotes it on first use).
  {
    RotRig r(&nvs);
    r.begin();
    r.c.loop();
    CHECK_EQ(r.t.auth, std::string("Bearer ") + kNewKey);  // next slot first
    r.t.open();
    r.c.loop();
    r.t.recv(kWelcomeProv);
    r.c.loop();
    CHECK(r.c.ready());
    CHECK_EQ(r.slot(EdgeKeyStore::Current), std::string(kNewKey));
    CHECK_EQ(r.slot(EdgeKeyStore::Next), std::string(""));
  }
  // Boot 2, case B: the platform discarded the new key: 401, then the current key at once.
  {
    EdgeMemoryKeyStore nvs2;
    nvs2.save(EdgeKeyStore::Current, "are_ep_prov_secret");
    nvs2.save(EdgeKeyStore::Next, kNewKey);
    RotRig r(&nvs2);
    r.begin();
    r.c.loop();
    CHECK_EQ(r.t.auth, std::string("Bearer ") + kNewKey);
    r.t.refuse(401);
    CHECK_EQ(r.c.retryDelayMs(), 0u);
    CHECK_EQ(r.slot(EdgeKeyStore::Next), std::string(""));  // the refused next key is gone
    r.c.loop();
    CHECK_EQ(r.t.connectCalls, 2);
    CHECK_EQ(r.t.auth, std::string("Bearer are_ep_prov_secret"));
    r.t.open();
    r.c.loop();
    r.t.recv(kWelcomeProv);
    r.c.loop();
    CHECK(r.c.ready());
    CHECK_EQ(r.slot(EdgeKeyStore::Current), std::string("are_ep_prov_secret"));
    // Both keys refused: the ordinary 401 backoff.
    r.t.drop();
    r.t.now += r.c.retryDelayMs();
    r.c.loop();
    r.t.refuse(401);
    CHECK(r.saw("unauthorized:401"));
    CHECK(r.c.retryDelayMs() >= 1000);
  }
  // Power lost between the two promotion writes: the new key is in both slots; it is used and cleaned up.
  {
    EdgeMemoryKeyStore nvs3;
    nvs3.save(EdgeKeyStore::Current, kNewKey);
    nvs3.save(EdgeKeyStore::Next, kNewKey);
    RotRig r(&nvs3);
    r.up();
    CHECK(r.c.ready());
    CHECK_EQ(r.slot(EdgeKeyStore::Next), std::string(""));
    CHECK(!r.saw("key_rotated:"));
  }
}

TEST(compiled_key_with_a_key_store_rotates_and_falls_back) {
  EdgeMemoryKeyStore nvs;
  FakeTransport t;
  EdgeClient c{t};
  c.device("relay1").event("tick");
  c.useKeyStore(nvs);
  c.begin("are_ep_test_secret", "router.test");
  c.loop();
  CHECK_EQ(t.auth, std::string("Bearer are_ep_test_secret"));
  t.open();
  c.loop();
  t.recv(R"({"v":2,"type":"welcome","epoch":1,"generation":1,"endpoint_id":"ep_test","accepted":{"relay1":[]},"pending":{}})");
  c.loop();
  std::string k;
  CHECK(nvs.load(EdgeKeyStore::Current, k) && k == "are_ep_test_secret");
  t.recv(R"({"v":2,"type":"rekey","id":"rk_9","key":"are_ep_test_new"})");
  t.recv(R"({"v":2,"type":"close","reason":"rekey"})");
  c.loop();
  CHECK_EQ(t.auth, std::string("Bearer are_ep_test_new"));
  // Reboot with the same compiled key: the stored new key wins, the compiled one stays the last fallback.
  FakeTransport t2;
  EdgeClient c2{t2};
  c2.device("relay1").event("tick");
  c2.useKeyStore(nvs);
  c2.begin("are_ep_test_secret", "router.test");
  c2.loop();
  CHECK_EQ(t2.auth, std::string("Bearer are_ep_test_new"));
  // A sketch flashed for another endpoint ignores the stored keys of the old one.
  FakeTransport t3;
  EdgeClient c3{t3};
  c3.device("relay1").event("tick");
  c3.useKeyStore(nvs);
  c3.begin("are_ep_other_k", "router.test");
  c3.loop();
  CHECK_EQ(t3.auth, std::string("Bearer are_ep_other_k"));
}

TEST(connect_403_is_enrollment_pending_after_a_restart) {
  RotRig r;
  r.store.save(EdgeKeyStore::Current, "are_ep_prov_secret");
  r.begin();
  r.c.loop();
  r.t.refuse(403);
  CHECK(r.saw("enrollment_pending:403"));
  CHECK(r.c.enrollmentPending());
}

// ---- Phase 4: MQTT transport, sleepy devices ---------------------------------------------------------------------

TEST(endpoint_id_from_key) {
  CHECK_EQ(EdgeProtocol::endpointIdFromKey("are_ep_6f021d5e8ec8215f0123_4a4626d4"), std::string("ep_6f021d5e8ec8215f0123"));
  CHECK_EQ(EdgeProtocol::endpointIdFromKey("are_ep_test_secret"), std::string("ep_test"));
  CHECK_EQ(EdgeProtocol::endpointIdFromKey("are_ep_test_"), std::string(""));
  CHECK_EQ(EdgeProtocol::endpointIdFromKey("are__secret"), std::string(""));
  CHECK_EQ(EdgeProtocol::endpointIdFromKey("arp_pk_x_y"), std::string(""));
  CHECK_EQ(EdgeProtocol::endpointIdFromKey(""), std::string(""));
}

TEST(transport_that_owns_keepalive_skips_the_90_s_rule) {
  Rig r;
  r.t.ownsKeepaliveFlag = true;
  r.up();
  int before = r.t.closeCalls;
  r.advance(200000, 1000);  // no frame for 200 s: MQTT keepalive, not the core, decides
  CHECK(r.c.ready());
  CHECK_EQ(r.t.closeCalls, before);
}

TEST(welcome_queued_and_idle) {
  Rig r;
  r.c.loop();
  r.t.open();
  r.c.loop();
  r.t.recv(R"({"v":2,"type":"welcome","epoch":1,"generation":1,"endpoint_id":"ep_test","accepted":{"relay1":["set_relay"]},"pending":{},"queued":2})");
  r.c.loop();
  CHECK(r.c.ready());
  CHECK_EQ(r.c.queuedCommands(), 2u);
  CHECK(!r.c.idle());  // two commands still to come
  r.command("c1", R"({"on":true})");
  CHECK(!r.c.idle());
  r.command("c2", R"({"on":false})");
  CHECK(r.c.idle());
  // A report waiting for its interval keeps the board awake until it is sent.
  EdgeFields<32> s;
  s.set("relay", false);
  r.relay->report(s);
  r.c.loop();
  r.relay->report(s);  // second report within 1 s: pending
  CHECK(!r.c.idle());
  r.advance(1100);
  CHECK(r.c.idle());
}

TEST(welcome_without_queued_is_idle_at_once) {
  Rig r;
  r.up();
  CHECK_EQ(r.c.queuedCommands(), 0u);
  CHECK(r.c.idle());
}

TEST(sleep_sends_the_frame_closes_and_comes_back_after_the_sleep) {
  Rig r;
  r.up();
  CHECK(!r.c.sleep(0));
  CHECK(!r.c.sleep(7 * 24 * 3600 + 1));
  int closes = r.t.closeCalls, connects = r.t.connectCalls;
  CHECK(r.c.sleep(300));
  JsonDocument f = parse(r.t.last());
  CHECK(f["type"] == "sleep");
  CHECK_EQ(f["for_s"].as<int>(), 300);
  CHECK_EQ(f["v"].as<int>(), 2);
  CHECK_EQ(r.t.closeCalls, closes + 1);
  CHECK(!r.c.ready());
  CHECK(r.statuses.back() == "asleep:");
  CHECK(!r.c.sleep(60));  // not ready any more
  r.advance(299000, 1000);
  CHECK_EQ(r.t.connectCalls, connects);  // still asleep
  r.advance(2000, 1000);
  CHECK_EQ(r.t.connectCalls, connects + 1);
  CHECK_EQ((int)r.c.failures(), 0);  // a sleep is not a failure
}

TEST(sleep_before_welcome_is_refused) {
  Rig r;
  r.c.loop();
  r.t.open();
  r.c.loop();
  CHECK(!r.c.sleep(60));
}

int main() {
  for (auto& t : tests()) {
    g_test = t.name;
    int before = g_failed;
    t.fn();
    printf("%s %s\n", g_failed == before ? "PASS" : "FAIL", t.name);
  }
  printf("\n%zu tests, %d checks, %d failed\n", tests().size(), g_checks, g_failed);
  return g_failed ? 1 : 0;
}

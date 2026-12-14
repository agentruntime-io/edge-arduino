// Host tests of the Lite build (compact codec, edge/lite/*.h). Frames are checked byte for byte against the golden
// vectors agentruntime-mcp-go's relay/edgecodec produces (test/vectors/compact_frames.json).
// Built without ArduinoJson on the include path: the Lite build must not need it.
#define EDGE_LITE_OUTBOX_RECORDS 64  // the vectors' hello says outbox ram 64
#define EDGE_LITE_HEARTBEAT_S 120
#define EDGE_LITE_MAX_RX 1024
#define EDGE_LOG_LEVEL 1
#define EDGE_ARDUINO_VERSION "0.3.0"  // the vectors' hello was recorded with edge-arduino/0.3.0

#include <stdio.h>
#include <string.h>

#include <string>

#include "FakeTransport.h"
#include "edge/lite/EdgeCore.h"

#ifdef ARDUINOJSON_VERSION
#error "the Lite build must not include ArduinoJson"
#endif

static int g_failed = 0, g_checks = 0;
static const char* g_test = "";
#define CHECK(c)                                                                         \
  do {                                                                                   \
    ++g_checks;                                                                          \
    if (!(c)) {                                                                          \
      ++g_failed;                                                                        \
      printf("  FAIL %s (%s:%d): %s\n", g_test, __FILE__, __LINE__, #c);                 \
    }                                                                                    \
  } while (0)
#define CHECK_HEX(got, want)                                                                                    \
  do {                                                                                                          \
    ++g_checks;                                                                                                 \
    std::string _g = hexOf(got);                                                                                \
    if (_g != (want)) {                                                                                         \
      ++g_failed;                                                                                               \
      printf("  FAIL %s (%s:%d)\n    got:  %s\n    want: %s\n", g_test, __FILE__, __LINE__, _g.c_str(), want); \
    }                                                                                                           \
  } while (0)

static std::string hexOf(const std::string& b) {
  static const char* h = "0123456789abcdef";
  std::string s;
  for (unsigned char c : b) s += h[c >> 4], s += h[c & 15];
  return s;
}
static std::string unhex(const char* x) {
  std::string out;
  for (size_t i = 0; x[i] && x[i + 1]; i += 2) {
    auto v = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    out += (char)(v(x[i]) << 4 | v(x[i + 1]));
  }
  return out;
}

// The golden vectors (relay/edgecodec testdata).
static const char* kHelloProfile =
    "01005b0101007804000000000100000000000004120003924d33601fda955ea4017072656c61792d627574746f6e2d312e300272656467652d61"
    "726475696e6f2f302e332e3004821840000590f400000000001840000000000000000000";
static const char* kWelcomeProfile = "02001a000000290000000100780000000a321432080101010100000000";
static const char* kCommandSetRelay = "1000160000050700000029ab83058de902f438271000010001";
static const char* kAckDoneFixed = "110009000005070001400101";
static const char* kEventLiveFixed = "20000a40000000010001010003";
static const char* kEventAckOne = "2100080001000000010100";
static const char* kStatePlainFixed = "2300080000000000010101";
static const char* kCommandDynamic = "10001a00000003000000013ebac592958c439803e8000100a1626f6ef5";

// The relay profile of the vectors' table (acme.relay_button v3, number 1042).
static const EdgeFieldSpec kSetRelayArgs[] = {{1, EdgeT_Bool, kEdgeFieldRequired, 0, "on"}};
static const EdgeFieldSpec kSetRelayResult[] = {{1, EdgeT_Bool, 0, 0, "relay"}};
static const EdgeFieldSpec kButtonFields[] = {{1, EdgeT_U16, 0, 0, "count"}};
static const EdgeFieldSpec kReadingFields[] = {
    {1, EdgeT_F32, kEdgeFieldRequired, 0, "celsius"}, {2, EdgeT_Str, 0, 20, "note"}, {3, EdgeT_I16, 0, 0, "delta"}};
static const EdgeFieldSpec kStateFields[] = {{1, EdgeT_Bool, 0, 0, "relay"}};
static const EdgeCommandSpec kCommands[] = {{1, "set_relay", {kSetRelayArgs, 1, 1}, {kSetRelayResult, 1, 1}}};
static const EdgeEventSpec kEvents[] = {{1, "button_pressed", {kButtonFields, 1, 1}}, {2, "reading", {kReadingFields, 3, 1}}};
static const EdgeResourceSpec kResources[] = {{0, "relay1", kCommands, 1, kEvents, 2, {kStateFields, 1, 1}}};
static const EdgeProfileRef kProfile{1042u, 3u, {0x92, 0x4d, 0x33, 0x60, 0x1f, 0xda, 0x95, 0x5e}, kResources, 1};

static int g_runs = 0;
static bool g_lastOn = false;

struct Rig {
  FakeTransport t;
  EdgeLite e{t};
  Rig(bool profile = true) {
    t.rnd = 1;  // boot 1, as the vectors
    if (profile) {
      e.useProfile(kProfile);
      e.onCommand(0, 1, [](const EdgeArgs& a, EdgeResult& r) {
        ++g_runs;
        g_lastOn = a.getBool(1);
        r.set(1, g_lastOn);
        return true;
      });
    }
    e.setFirmwareVersion("relay-button-1.0");
    e.begin("are_ep_test_secret");
  }
  void up(const char* welcome = kWelcomeProfile) {
    e.loop();
    t.open();
    e.loop();  // hello
    t.recvBin(unhex(welcome));
  }
  void advance(uint32_t ms, uint32_t step = 100) {
    for (uint32_t d = 0; d < ms; d += step) {
      t.now += step;
      e.loop();
    }
  }
};

#define TEST(name)                   \
  static void test_##name();         \
  static struct Reg_##name {         \
    Reg_##name() { add(#name, test_##name); } \
  } reg_##name;                      \
  static void test_##name()

struct T {
  const char* name;
  void (*fn)();
};
static T g_tests[64];
static int g_n = 0;
static void add(const char* n, void (*f)()) { g_tests[g_n++] = {n, f}; }

TEST(hello_matches_the_vector) {
  Rig r;
  r.e.loop();
  r.t.open();
  r.e.loop();
  CHECK(r.t.sentBin.size() == 1);
  CHECK_HEX(r.t.sentBin[0], kHelloProfile);
}

TEST(welcome_command_ack_match_the_vectors) {
  Rig r;
  r.up();
  CHECK(r.e.ready());
  CHECK(r.e.epoch() == 41 && r.e.generation() == 1 && r.e.heartbeatS() == 120);
  CHECK(r.e.accepted(0, 1));
  g_runs = 0;
  r.t.recvBin(unhex(kCommandSetRelay));
  CHECK(g_runs == 1 && g_lastOn);
  CHECK_HEX(r.t.lastBin(), kAckDoneFixed);
  // The same command again (same key, a new attempt): answered from the record, not run again.
  std::string again = unhex(kCommandSetRelay);
  again[6] = 0x08;  // seq 1288
  r.t.recvBin(again);
  CHECK(g_runs == 1);
  std::string ack = r.t.lastBin();
  CHECK(ack.size() == 12 && (uint8_t)ack[9] == 0x44);  // replayed + result present
}

TEST(event_state_and_ack_match_the_vectors) {
  Rig r;
  r.up();
  EdgeFields<16> p;
  p.set(1, 3);
  CHECK(r.e.emit(0, 1, p) == EdgeLiteEmit::BufferedVolatile);
  EdgeFields<8> s;
  s.set(1, true);
  CHECK(r.e.report(0, s));
  EdgeFields<8> tooSmall;
  CHECK(!tooSmall.set(1, 70000));  // 10 bytes: refused, and the value is never sent in part
  CHECK(r.e.emit(0, 1, tooSmall) == EdgeLiteEmit::NotAccepted);
  r.e.loop();
  bool sawEvent = false, sawState = false;
  for (auto& f : r.t.sentBin) {
    if (hexOf(f) == kEventLiveFixed) sawEvent = true;
    if (hexOf(f) == kStatePlainFixed) sawState = true;
  }
  CHECK(sawEvent);
  CHECK(sawState);
  CHECK(!r.e.idle());
  r.t.recvBin(unhex(kEventAckOne));
  CHECK(r.e.idle());
}

TEST(typed_fixed_values_round_trip) {
  // reading: celsius float32 required, note string optional, delta int16 optional.
  EdgeFields<64> p;
  p.set(1, 21.5);
  p.set(3, -4);
  uint8_t out[32];
  int n = p.write(&kEvents[1].fields, false, out, sizeof(out));
  CHECK_HEX(std::string((char*)out, n), "0241ac0000fffc");  // the vector's payload: bitmap (delta), 21.5f, -4
  EdgeArgs a(out, (size_t)n, &kEvents[1].fields);
  CHECK(a.getFloat(1) == 21.5);
  CHECK(a.getInt("delta") == -4);
  CHECK(!a.has(2));
  EdgeFields<16> bad;
  bad.set(3, 70000);  // over int16
  bad.set(1, 1.0);
  CHECK(bad.write(&kEvents[1].fields, false, out, sizeof(out)) < 0);
  EdgeFields<16> missing;
  missing.set(3, 1);
  CHECK(missing.write(&kEvents[1].fields, false, out, sizeof(out)) < 0);  // celsius is required
}

TEST(refusals_never_run_the_handler) {
  Rig r;
  r.up();
  g_runs = 0;
  std::string stale = unhex(kCommandSetRelay);
  stale[10] = 0x30;  // epoch 48: not this session
  r.t.recvBin(stale);
  CHECK(g_runs == 0);
  CHECK_HEX(r.t.lastBin(), "0600061101" "00000507");  // error stale_session (17), command seq 1287
  std::string journal = unhex(kCommandSetRelay);
  journal[23] = 0x01;  // journal-tracked
  journal[14] = 0x77;  // another command key
  r.t.recvBin(journal);
  CHECK(g_runs == 0);
  CHECK((uint8_t)r.t.lastBin()[3] == 32);  // journal_required
}

TEST(recheck_answers_from_the_window) {
  Rig r;
  r.up();
  r.t.recvBin(unhex(kCommandSetRelay));
  // recheck: [the command (seq 1287, its key)], [unknown key, seq 2000, this boot], [unknown key, older boot]
  std::string cmd = unhex(kCommandSetRelay);
  std::string ck = cmd.substr(11, 8);
  std::string f = std::string("\x14\x00\x41\x00\x03", 5);
  auto item = [](uint32_t seq, uint32_t boot, const std::string& key) {
    std::string s;
    for (int i = 3; i >= 0; --i) s += (char)(seq >> (8 * i));
    s += std::string("\x00\x00\x00\x01", 4);
    for (int i = 3; i >= 0; --i) s += (char)(boot >> (8 * i));
    return s + key + std::string("\x00", 1);
  };
  f += item(1287, 1, ck) + item(2000, 1, std::string(8, 'z')) + item(5, 9, std::string(8, 'y'));
  size_t before = r.t.sentBin.size();
  r.t.recvBin(f);
  CHECK(r.t.sentBin.size() == before + 3);
  CHECK((uint8_t)r.t.sentBin[before][9] == 0);      // done
  CHECK((uint8_t)r.t.sentBin[before + 1][9] == 3);  // not_executed: newer than anything this boot saw
  CHECK((uint8_t)r.t.sentBin[before + 2][9] == 4);  // forgotten
}

TEST(device_pings_and_drops_a_silent_connection) {
  Rig r;
  r.up();
  r.advance(119000, 1000);
  bool pinged = false;
  for (auto& f : r.t.sentBin) pinged |= hexOf(f) == "030000";
  CHECK(!pinged);
  r.advance(2000, 1000);
  CHECK(hexOf(r.t.lastBin()) == "030000");
  r.t.recvBin(unhex("040000"));  // pong
  CHECK(r.e.ready());
  r.advance(151000, 1000);  // H + 30 s without a frame
  CHECK(!r.e.ready());
  r.t.recvBin(unhex("030000"));  // a server ping is answered (any time)
}

TEST(server_shutdown_waits_exactly_the_hint) {
  Rig r;
  r.up();
  r.t.recvBin(unhex("050006040100000fa0"));  // close server_shutdown, reconnect after 4000 ms
  CHECK(!r.e.ready());
  int calls = r.t.connectCalls;
  r.advance(3900, 100);
  CHECK(r.t.connectCalls == calls);
  r.advance(300, 100);
  CHECK(r.t.connectCalls == calls + 1);
}

TEST(dynamic_description_hello_and_text_keys) {
  Rig r(false);
  auto& relay = r.e.device("relay1", "Living room switch");
  relay.command("set_relay", R"({"type":"object","properties":{"on":{"type":"boolean"}}})", "undoable",
                [](const EdgeArgs& a, EdgeResult& res) {
                  ++g_runs;
                  res.set("relay", a.getBool("on"));
                  return true;
                });
  relay.event("button_pressed");
  r.e.loop();
  r.t.open();
  r.e.loop();
  std::string hello = r.t.sentBin[0];
  CHECK((uint8_t)hello[4] == 0x02);  // capabilities, no profile
  CHECK(hello.find(R"({"resources":[{"key":"relay1","resource_type":"device","name":"Living room switch","commands":{"set_relay":{"class":"undoable","input_schema":{"type":"object","properties":{"on":{"type":"boolean"}}}}},"events":{"button_pressed":{}}}]})") != std::string::npos);
  // welcome with epoch 1, one resource, set_relay accepted
  r.t.recvBin(unhex("02001a000000010000000100780000000a321432080101010100000000"));
  CHECK(r.e.ready());
  g_runs = 0;
  r.t.recvBin(unhex(kCommandDynamic));
  CHECK(g_runs == 1);
  std::string ack = r.t.lastBin();
  CHECK(hexOf(ack).find("a16572656c6179f5") != std::string::npos);  // {"relay": true} with a text key
  EdgeFields<24> p;  // a name-keyed value also keeps the name's pointer
  p.set("count", 3);
  CHECK(relay.emit("button_pressed", p) == EdgeLiteEmit::BufferedVolatile);
  CHECK(relay.emit("nope") == EdgeLiteEmit::NotAccepted);
}

TEST(overflow_drops_the_oldest_and_reports_it) {
  Rig r;
  for (int i = 0; i < 70; ++i) {  // 64 records; 6 over: the oldest are dropped, one drop report covers them
    EdgeFields<16> p;
    p.set(1, i);
    CHECK(r.e.emit(0, 1, p) == EdgeLiteEmit::BufferedVolatile);
  }
  r.up();
  r.advance(1000, 100);
  // Records 7..64 and 66..71 are kept, the drop report (hseq 65) covers 1..6. Acknowledge 7..64 (generation 0 of
  // the records made before the welcome, boot 1) so the window frees and the drop report goes.
  r.t.recvBin(unhex("2100100100000000000000010100000007" "3a00"));
  r.advance(1000, 100);
  bool sawDrop = false;
  for (auto& f : r.t.sentBin)
    if ((uint8_t)f[0] == 0x22) sawDrop = true;
  CHECK(sawDrop);
}

// A second profile for the typed tests: resource 1 "types" with CBOR values (the shape of conformance profile 901).
static const EdgeFieldSpec kEchoFields[] = {{1, EdgeT_Bool, kEdgeFieldRequired, 0, "b"},
                                            {2, EdgeT_Array, 0, 0, "arr"},
                                            {3, EdgeT_Object, 0, 0, "obj"},
                                            {4, EdgeT_Any, 0, 0, "any"}};
static const EdgeFieldSpec kBigArgs[] = {{1, EdgeT_U32, kEdgeFieldRequired, 0, "bytes"}};
static const EdgeFieldSpec kBigResult[] = {{1, EdgeT_Str, 0, 255, "data"}};
static const EdgeCommandSpec kTypesCommands[] = {{1, "echo", {kEchoFields, 4, 0}, {kEchoFields, 4, 0}},
                                                 {2, "big", {kBigArgs, 1, 0}, {kBigResult, 1, 0}}};
static const EdgeResourceSpec kResourcesT[] = {{0, "relay1", kCommands, 1, kEvents, 2, {kStateFields, 1, 1}},
                                               {1, "types", kTypesCommands, 2, nullptr, 0, {nullptr, 0, 0}}};
static const EdgeProfileRef kProfileT{901u, 1u, {1, 2, 3, 4, 5, 6, 7, 8}, kResourcesT, 2};

// A command frame (spec 3.5.3): seq, epoch 41, an 8-byte key of `keyByte`, ttl_ms, res, cmd, flags, args.
static std::string commandFrame(uint32_t seq, uint8_t keyByte, uint16_t ttl, uint8_t res, uint8_t cmd, const std::string& args) {
  std::string b;
  for (int i = 3; i >= 0; --i) b += (char)(seq >> (8 * i));
  b += std::string("\x00\x00\x00\x29", 4);
  b += std::string(8, (char)keyByte);
  b += (char)(ttl >> 8), b += (char)ttl;
  b += (char)res, b += (char)cmd, b += (char)0;
  b += args;
  std::string f;
  f += (char)0x10, f += (char)(b.size() >> 8), f += (char)b.size();
  return f + b;
}

static int g_bigRuns = 0;

struct TypedRig : Rig {
  TypedRig() : Rig(false) {
    e.useProfile(kProfileT);
    e.onCommand(1, 1, [](const EdgeArgs& a, EdgeResult& r) {  // echo: b typed, the nested fields copied raw
      r.set(1, a.getBool(1));
      for (uint8_t n = 2; n <= 4; ++n) {
        const uint8_t* p;
        size_t len;
        if (a.getRaw(n, &p, &len)) r.setRaw(n, p, len);
      }
      return true;
    });
    e.onCommand(1, 2, [](const EdgeArgs& a, EdgeResult& r) {  // big: a string of `bytes` characters
      ++g_bigRuns;
      std::string data((size_t)a.getUint(1), 'x');
      r.set(1, data.c_str());
      return true;
    });
  }
};

TEST(raw_cbor_items_round_trip) {
  // {1: true, 2: [1, -2, 300], 3: {1: -7, 2: "in"}, 4: {"k": [1, "two", null, true]}}
  std::string args = unhex("a401f50283012119012c03a201260262696e04a1616b84016374776ff6f5");
  EdgeArgs a((const uint8_t*)args.data(), args.size(), &kTypesCommands[0].args);
  const uint8_t* p = nullptr;
  size_t len = 0;
  CHECK(a.getRaw(2, &p, &len) && hexOf(std::string((const char*)p, len)) == "83012119012c");
  CHECK(a.getRaw("obj", &p, &len) && hexOf(std::string((const char*)p, len)) == "a201260262696e");
  CHECK(a.getRaw(4, &p, &len) && hexOf(std::string((const char*)p, len)) == "a1616b84016374776ff6f5");
  CHECK(a.getRaw(1, &p, &len) && len == 1);  // any field of a CBOR value
  CHECK(!a.getRaw(9, &p, &len));             // absent
  // Copied into a result: the same bytes come out, keyed by field number.
  EdgeFields<128> r;
  r.set(1, true);
  for (uint8_t n = 2; n <= 4; ++n)
    if (a.getRaw(n, &p, &len)) CHECK(r.setRaw(n, p, len));
  uint8_t out[128];
  int n = r.write(&kTypesCommands[0].result, true, out, sizeof(out));
  CHECK(n > 0 && std::string((char*)out, (size_t)n) == args);
  // Dynamic mode: text keys.
  EdgeFields<128> d;
  CHECK(d.setRaw("arr", (const uint8_t*)"\x82\x01\x02", 3));
  n = d.write(nullptr, false, out, sizeof(out));
  CHECK_HEX(std::string((char*)out, (size_t)n), "a163617272820102");
  // Not one well-formed item: refused. A fixed value never takes a raw item.
  EdgeFields<32> bad;
  CHECK(!bad.setRaw(1, (const uint8_t*)"\x82\x01", 2));
  CHECK(!bad.setRaw(1, (const uint8_t*)"\x01\x02", 2));
  EdgeFields<32> fixedRaw;
  CHECK(fixedRaw.setRaw(1, (const uint8_t*)"\xf5", 1));
  CHECK(fixedRaw.write(&kCommands[0].result, false, out, sizeof(out)) == -1);
  // A fixed value has no CBOR items.
  uint8_t fixedArgs[] = {0x01};
  EdgeArgs fa(fixedArgs, 1, &kCommands[0].args);
  CHECK(fa.getBool(1) && !fa.getRaw(1, &p, &len));
}

TEST(typed_echo_required_field_and_truncated_result) {
  TypedRig r;
  r.up();
  std::string args = unhex("a401f50283012119012c03a201260262696e04a1616b84016374776ff6f5");
  r.t.recvBin(commandFrame(7, 0x41, 10000, 1, 1, args));
  std::string ack = r.t.lastBin();
  CHECK((uint8_t)ack[0] == 0x11 && (uint8_t)ack[9] == 0x40);  // done, result present
  CHECK(ack.substr(10) == args);                               // every field back, keyed by number
  // b (required) missing: refused invalid_args, the handler never runs.
  r.t.recvBin(commandFrame(8, 0x42, 10000, 1, 1, unhex("a10280")));
  CHECK_HEX(r.t.lastBin(), "0600061c0100000008");
  // ttl_ms 0: expired before it could run.
  r.t.recvBin(commandFrame(9, 0x43, 0, 1, 1, args));
  CHECK_HEX(r.t.lastBin(), "060006120100000009");
  // A result larger than the handler's buffer: done, result_truncated, no result.
  g_bigRuns = 0;
  r.t.recvBin(commandFrame(10, 0x44, 10000, 1, 2, unhex("a1011a00011170")));  // bytes 70000
  CHECK(g_bigRuns == 1);
  CHECK_HEX(r.t.lastBin(), "1100070000000a010210");
  // Its duplicate answers replayed and truncated, without running again.
  r.t.recvBin(commandFrame(11, 0x44, 10000, 1, 2, unhex("a1011a00011170")));
  CHECK(g_bigRuns == 1);
  CHECK_HEX(r.t.lastBin(), "1100070000000b010214");
}

TEST(bad_frames_close_the_connection) {
  const char* cases[] = {
      "21000a000000",          // event_ack whose length says 10 with 3 bytes following
      "21ffff00000003000000",  // event_ack with the extended length (MCP frames only)
      "21",                    // shorter than a header
  };
  for (const char* c : cases) {
    Rig r;
    r.up();
    int connects = r.t.connectCalls, closes = r.t.closeCalls;
    r.t.recvBin(unhex(c));
    CHECK_HEX(r.t.lastBin(), "0600020100");  // error invalid_frame
    CHECK(!r.e.ready() && r.t.closeCalls == closes + 1);
    r.advance(2100, 100);  // reconnects with the backoff (1-2 s after a welcome)
    CHECK(r.t.connectCalls == connects + 1);
  }
  Rig r;  // a text frame on a compact session
  r.up();
  r.t.recv("{\"v\":2,\"type\":\"ping\"}");
  CHECK_HEX(r.t.lastBin(), "0600020100");
  CHECK(!r.e.ready());
}

TEST(frame_over_max_rx_is_refused_and_the_connection_stays) {
  Rig r;
  r.e.setMaxRx(64);
  r.e.loop();
  r.t.open();
  r.e.loop();
  CHECK((uint8_t)r.t.sentBin[0][7] == 0 && (uint8_t)r.t.sentBin[0][8] == 64);  // hello max_rx 64
  r.t.recvBin(unhex(kWelcomeProfile));
  std::string big = std::string("\x21\x00\x50", 3) + std::string(80, '\0');
  r.t.recvBin(big);
  CHECK_HEX(r.t.lastBin(), "0600020300");  // frame_too_large
  CHECK(r.e.ready());
  Rig r2;  // setMaxRx only lowers EDGE_LITE_MAX_RX (1024 here)
  r2.e.setMaxRx(60000);
  r2.e.loop();
  r2.t.open();
  r2.e.loop();
  CHECK((uint8_t)r2.t.sentBin[0][7] == 0x04 && (uint8_t)r2.t.sentBin[0][8] == 0x00);
}

TEST(welcome_heartbeat_is_honoured) {
  Rig r;
  r.up("02001a00000029000000010" "01e" "0000000a321432080101010100000000");  // heartbeat_s 30
  CHECK(r.e.heartbeatS() == 30);
  r.advance(29000, 500);
  bool pinged = false;
  for (auto& f : r.t.sentBin) pinged |= hexOf(f) == "030000";
  CHECK(!pinged);
  r.advance(1500, 500);
  CHECK_HEX(r.t.lastBin(), "030000");
  r.t.recvBin(unhex("040000"));  // pong at t
  size_t before = r.t.sentBin.size();
  r.advance(29000, 500);
  CHECK(r.t.sentBin.size() == before);  // quiet until H after the pong
  r.advance(1500, 500);
  CHECK_HEX(r.t.lastBin(), "030000");  // the second ping goes unanswered
  CHECK(r.e.ready());
  r.advance(28000, 500);  // pong + 58 s
  CHECK(r.e.ready());
  r.advance(2000, 500);  // pong + H + 30 s
  CHECK(!r.e.ready());
}

TEST(split_recheck_lists_are_answered) {
  auto item = [](uint32_t seq, uint32_t gen, uint8_t key) {
    std::string s;
    for (int i = 3; i >= 0; --i) s += (char)(seq >> (8 * i));
    for (int i = 3; i >= 0; --i) s += (char)(gen >> (8 * i));
    s += std::string("\x00\x00\x00\x01", 4);  // boot 1 (this one)
    return s + std::string(8, (char)key) + std::string("\x00", 1);
  };
  // The welcome carries 2 items and says more follow; two recheck frames bring 30 and 8 more.
  std::string w = unhex("00000029000000010078000001" "0a32143208010101010000");
  w += (char)2;
  w += item(5000, 1, 1) + item(5001, 1, 2);
  w += (char)0;
  std::string wf = std::string("\x02", 1) + (char)(w.size() >> 8) + (char)w.size() + w;
  Rig r;
  r.e.loop();
  r.t.open();
  r.e.loop();
  r.t.recvBin(wf);
  CHECK(r.e.ready());
  auto recheck = [&](uint8_t flags, uint32_t first, int n, uint32_t gen) {
    std::string b;
    b += (char)flags, b += (char)n;
    for (int i = 0; i < n; ++i) b += item(first + i, gen, (uint8_t)(10 + i));
    r.t.recvBin(std::string("\x14", 1) + (char)(b.size() >> 8) + (char)b.size() + b);
  };
  recheck(1, 5002, 30, 1);
  recheck(0, 5032, 7, 1);
  recheck(0, 6000, 1, 99);  // another generation
  int notExecuted = 0, forgotten = 0;
  for (auto& f : r.t.sentBin) {
    if ((uint8_t)f[0] != 0x13) continue;
    if ((uint8_t)f[9] == 3) ++notExecuted;
    if ((uint8_t)f[9] == 4) ++forgotten;
  }
  CHECK(notExecuted == 39);
  CHECK(forgotten == 1);
}

int main() {
  for (int i = 0; i < g_n; ++i) {
    g_test = g_tests[i].name;
    int before = g_failed;
    g_tests[i].fn();
    printf("%s %s\n", g_failed == before ? "PASS" : "FAIL", g_test);
  }
  printf("\n%d tests, %d checks, %d failed\n", g_n, g_checks, g_failed);
  printf("sizeof(EdgeLite) = %zu bytes (host, 64-bit)\n", sizeof(EdgeLite));
  return g_failed ? 1 : 0;
}

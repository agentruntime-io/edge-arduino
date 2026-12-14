// The demo device (relay + button + state) on the desktop, using the real protocol core over HostWsTransport.
// It runs against the conformance server:
//   build/host_client --host 127.0.0.1 --port 8787 --key are_ep_conformance_localtest
// The conformance server starts it itself (-client) and adds the pass's flags (PORTING.md section 4): --codec json
// runs this file's device on the full build (JSON v2), --codec compact the same device on the Lite build
// (host_lite.cpp). --compact-checks adds resource "types" (echo, mixed, big), --profile N announces profile N
// (901: conformance/profile_901.json, test/host/profile_901.h) instead of the capability document, --profile-hash HEX
// sends that hash instead of the pinned one, and --max-rx N says max_rx N in hello.
// or, provisioning itself first (the key is kept in --key-file across runs, like NVS across boots):
//   build/host_client --provision arp_pk_conformance_localtest --hardware-id AA:BB:CC:DD:EE:01 --key-file build/edge.key
// After every welcome it reports its state and presses the button once; it applies a desired relay state; after the
// first welcome it also sends a burst of 100 events (the outbox keeps them, dropping the oldest beyond 64 with a drop report, and sends them at 50 at once, then 10 per second, at most 8 unacked). It exits after a "revoked" close, or after
// --seconds.
// With --ota DIR it runs the over-the-air checks instead (conformance server -ota): it trusts the published test key
// "a", keeps its "flash" and "NVS" in DIR, and on a restart builds a new client from DIR, like a board booting.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <chrono>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <thread>

#include "HostFileStore.h"
#include "HostHttpClient.h"
#include "HostMqttTransport.h"
#include "HostOtaPlatform.h"
#include "HostWsTransport.h"
#include "edge/EdgeClient.h"
#include "edge/EdgeOta.h"
#include "host_device.h"
#include "profile_901.h"

// The published TEST key "a" of test/vectors/ota_vectors.json (the conformance server signs with it).
static const char kTestSigningKey[] = "-----BEGIN PUBLIC KEY-----\n"
                                      "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE6J65EiIB6hMEzBRDIUSjDDYZKq1n\n"
                                      "aMMCSf1wxJR7R4jhvyibrHJ2YpWyn1R0xFH/9Yz2til98xgycuPF4rKjhA==\n"
                                      "-----END PUBLIC KEY-----\n";

// Boots from `dir` until no restart is asked for; each boot is a fresh client, like a board after esp_restart().
static int runOta(const std::string& dir, const std::string& host, int port, const std::string& key, int seconds) {
  auto start = std::chrono::steady_clock::now();
  for (int boot = 1;; ++boot) {
    HostOtaPlatform platform(dir);
    // The firmware version of the running "image": the manifest's version once an update booted it.
    std::string fw = "host-demo-1.0", rec;
    if (platform.load("pending", rec)) {
      JsonDocument d;
      if (!deserializeJson(d, rec) && platform.runningSlot() == (d["slot"] | "")) fw = d["version"] | "host-demo-1.0";
    }
    printf("[client] boot %d from slot %s, fw %s\n", boot, platform.runningSlot().c_str(), fw.c_str());
    HostWsTransport transport;
    EdgeClient edge(transport);
    edge.setFirmwareVersion(fw.c_str());
    edge.setLogger([](const char* line) { printf("[client] %s\n", line); });
    edge.onStatus([](EdgeStatus s, const char* d) { printf("[client] status %s %s\n", edgeStatusName(s), d); });
    edge.device("relay1", "Living room switch").event("button_pressed");
    if (!edge.enableOta("pump-ctl", kTestSigningKey, 1, platform)) {
      printf("[client] ota could not be enabled\n");
      return 1;
    }
    edge.begin(key.c_str(), host.c_str(), (uint16_t)port);
    while (!edge.stopped() && !platform.restartRequested) {
      edge.loop();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      if (std::chrono::steady_clock::now() - start > std::chrono::seconds(seconds)) {
        printf("[client] stopped: time limit\n");
        return 0;
      }
    }
    if (!platform.restartRequested) return 0;
    printf("[client] restarting\n");
    edge.end();
  }
}

// ---------------------------------------------------------------------------------------------------------------
// --reliability: the test device of the conformance server's -reliability mode (RC1-RC10). It keeps its journal and
// outbox in --store DIR (HostFileStore) and its test state (execution counts, began/did marks for the resolver, the
// resolver mode) in DIR.state next to it, so a restart keeps both, like flash. The conformance run script restarts it
// whenever it exits with a code other than 0 (a crash at a fault point is exit 137, the restart command exit 3).
//   resource "rel": pulse (final, journal), count (read_only), slow (undoable), level (undoable, desired_state),
//   emit_test, status, store_fault, gen, restart, factory_reset, resolver; events tick (ram), note (ram, drop_newest),
//   door (persistent), alarm (persistent, fallback ram, drop_newest).
// Faults: a command's args may carry "fault": "<point>:<crash|drop>" (points 3-7 of the reliability spec, 12.1);
// EDGE_TEST_FAULT=<point>:<kind> arms the first journal-tracked command of the process the same way.

struct TestState {
  std::string path;
  JsonDocument d;
  void load() {
    std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    if (f) ss << f.rdbuf();
    if (ss.str().empty() || deserializeJson(d, ss.str())) d.to<JsonObject>();
  }
  void save() {
    std::string s;
    serializeJson(d, s);
    std::string tmp = path + ".tmp";
    {
      std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
      f << s;
    }
    std::remove(path.c_str());
    std::rename(tmp.c_str(), path.c_str());
  }
  int count(const char* k) { return d["counts"][k] | 0; }
  void bump(const char* k) {
    d["counts"][k] = count(k) + 1;
    save();
  }
  bool has(const char* list, const char* id) {
    for (JsonVariantConst v : d[list].as<JsonArrayConst>())
      if (v == id) return true;
    return false;
  }
  void add(const char* list, const char* id) {
    if (!d[list].is<JsonArray>()) d[list].to<JsonArray>();
    d[list].add(id);
    save();
  }
};

static int runReliability(const std::string& host, int port, const std::string& key, bool mqtt, const std::string& dir,
                          int seconds) {
  HostWsTransport wsTransport;
  HostMqttTransport mqttTransport;
  EdgeTransport& transport = mqtt ? static_cast<EdgeTransport&>(mqttTransport) : wsTransport;
  EdgeClient edge(transport);
  HostFileStore store(dir);
  TestState st;
  st.path = dir + ".state";
  st.load();
  edge.setFirmwareVersion("host-reliability-1.0");
  edge.setLogger([](const char* line) { printf("[client] %s\n", line); });
  edge.onStatus([](EdgeStatus s, const char* d) { printf("[client] status %s %s\n", edgeStatusName(s), d); });
  edge.useStore(store);
  edge.setJournalSlots(4);
  edge.setOutboxCapacity(32, 8 * 1024, 16);

  int exitCode = -1;  // >= 0: leave after this loop iteration
  uint32_t tickMs = 0, doorMs = 0, lastTick = 0, lastDoor = 0;
  std::string currentId;

  auto& rel = edge.device("rel", "Reliability test device");
  rel.command("pulse", R"({"type":"object","properties":{"fault":{"type":"string"},"level":{}}})", "final",
              [&](JsonObject, JsonObject result) {
                st.add("began", currentId.c_str());
                st.bump("pulse");  // the action: one persistent count per execution
                st.add("did", currentId.c_str());
                result["pulses"] = st.count("pulse");
                return true;
              },
              "Counts one execution", [] {
                EdgeCommandOptions o;
                o.delivery = "confirmed";
                return o;
              }());
  rel.command("count", R"({"type":"object"})", "read_only", [&](JsonObject, JsonObject result) {
    result["pulse"] = st.count("pulse");
    result["slow"] = st.count("slow");
    result["level"] = st.count("level");
    return true;
  });
  rel.command("slow", R"({"type":"object","properties":{"ms":{"type":"integer"}}})", "undoable",
              [&](JsonObject args, JsonObject result) {
                int ms = args["ms"] | 0;
                std::this_thread::sleep_for(std::chrono::milliseconds(ms));
                st.bump("slow");
                result["slept_ms"] = ms;
                return true;
              });
  rel.command("level", R"({"type":"object","properties":{"level":{"type":"integer"}}})", "undoable",
              [&](JsonObject args, JsonObject result) {
                st.bump("level");
                result["level"] = args["level"];
                return true;
              },
              nullptr, [] {
                EdgeCommandOptions o;
                o.delivery = "desired_state";
                return o;
              }());
  rel.command("emit_test",
              R"({"type":"object","properties":{"event":{"type":"string"},"n":{"type":"integer"},"bytes":{"type":"integer"},"pump":{"type":"boolean"}},"required":["event"]})",
              "undoable", [&](JsonObject args, JsonObject result) {
                std::string ev = args["event"] | "";
                int n = args["n"] | 1;
                int bytes = args["bytes"] | 0;
                bool pump = args["pump"] | false;
                JsonObject outcomes = result["outcomes"].to<JsonObject>();
                JsonArray firsts = result["ids_hint"].to<JsonArray>();
                (void)firsts;
                for (int i = 0; i < n; ++i) {
                  JsonDocument p;
                  p["i"] = i;
                  if (bytes > 0) p["pad"] = std::string((size_t)bytes, 'x');
                  EdgeEmit e = rel.emit(ev.c_str(), p.as<JsonVariantConst>());
                  outcomes[e.name()] = (outcomes[e.name()] | 0) + 1;
                  if (pump) {
                    edge.loop();  // a handler may keep the network going; no other command runs meanwhile
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                  }
                }
                return true;
              });
  rel.command("status", R"({"type":"object"})", "read_only", [&](JsonObject, JsonObject result) {
    JsonDocument h;
    deserializeJson(h, edge.storageHealthJson());
    result["storage"] = h;
    result["boot"] = edge.boot();
    result["generation"] = edge.generation();
    result["outbox_ram"] = (unsigned)edge.outboxRam();
    result["outbox_persistent"] = (unsigned)edge.outboxPersistent();
    result["budget_left"] = edge.budgetLeft();
    result["journal_id"] = edge.journalId();
    return true;
  });
  rel.command("store_fault", R"({"type":"object","properties":{"fail":{"type":"boolean"}}})", "undoable",
              [&](JsonObject args, JsonObject result) {
                store.failWrites = args["fail"] | false;
                result["fail"] = store.failWrites;
                return true;
              });
  rel.command("gen", R"({"type":"object","properties":{"tick_ms":{"type":"integer"},"door_ms":{"type":"integer"}}})",
              "undoable", [&](JsonObject args, JsonObject result) {
                tickMs = args["tick_ms"] | 0;
                doorMs = args["door_ms"] | 0;
                lastTick = lastDoor = transport.millis();
                result["tick_ms"] = tickMs;
                result["door_ms"] = doorMs;
                return true;
              });
  rel.command("restart", R"({"type":"object"})", "undoable", [&](JsonObject, JsonObject) {
    exitCode = 3;
    return true;
  });
  rel.command("factory_reset", R"({"type":"object"})", "final", [&](JsonObject, JsonObject) {
    exitCode = 4;  // the store is wiped after the ack has gone out
    return true;
  });
  rel.command("resolver", R"({"type":"object","properties":{"mode":{"type":"string"}}})", "undoable",
              [&](JsonObject args, JsonObject result) {
                st.d["resolver"] = args["mode"] | "off";
                st.save();
                result["mode"] = st.d["resolver"];
                return true;
              });
  EdgeEventOptions persist;
  persist.durability = EdgeDurability::Persistent;
  EdgeEventOptions alarm = persist;
  alarm.fallbackRam = true;
  alarm.overflow = EdgeOverflow::DropNewest;
  EdgeEventOptions note;
  note.overflow = EdgeOverflow::DropNewest;
  rel.event("tick").event("note", nullptr, nullptr, note).event("door", nullptr, nullptr, persist);
  rel.event("alarm", nullptr, nullptr, alarm);

  // The resolver (RC1 variant): the test state says whether the action began and finished.
  if (std::string(st.d["resolver"] | "off") == "counter") {
    edge.onInterrupted([&](const EdgeInterrupted& in) {
      if (st.has("did", in.id)) return EdgeVerdict::done(R"({"resolved_by":"counter"})");
      if (st.has("began", in.id)) return EdgeVerdict::failed("partial");
      return EdgeVerdict::failed("not_started");
    });
  }
  // Fault hook (12.1): points 3-7 of journal-tracked commands.
  std::string envFault = getenv("EDGE_TEST_FAULT") ? getenv("EDGE_TEST_FAULT") : "";
  edge.onTestFault([&](int point, JsonObjectConst frame) {
    currentId = frame["id"] | "";
    std::string f = frame["args"]["fault"] | "";
    if (f.empty() && !envFault.empty()) {
      f = envFault;
      if (point == 7) envFault.clear();  // first journal-tracked command only
    }
    if (f.empty() || atoi(f.c_str()) != point) return false;
    bool crash = f.find("crash") != std::string::npos;
    printf("[client] fault %s at boundary %d of %s\n", crash ? "crash" : "drop", point, currentId.c_str());
    fflush(stdout);
    if (crash) std::_Exit(137);
    return true;
  });

  edge.begin(key.c_str(), host.c_str(), (uint16_t)port);
  printf("[client] boot %u, generation %u, journal %s\n", edge.boot(), edge.generation(), edge.journalId());
  auto start = std::chrono::steady_clock::now();
  while (!edge.stopped()) {
    edge.loop();
    uint32_t now = transport.millis();
    if (tickMs && now - lastTick >= tickMs) {
      lastTick = now;
      rel.emit("tick");
    }
    if (doorMs && now - lastDoor >= doorMs) {
      lastDoor = now;
      rel.emit("door");
    }
    if (exitCode >= 0) {
      for (int i = 0; i < 20; ++i) {  // let the ack go out
        edge.loop();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      if (exitCode == 4) {
        store.wipe();
        printf("[client] factory reset: store wiped\n");
      }
      printf("[client] restarting (exit %d)\n", exitCode);
      fflush(stdout);
      edge.end();
      return exitCode;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    if (std::chrono::steady_clock::now() - start > std::chrono::seconds(seconds)) {
      printf("[client] stopped: time limit\n");
      return 0;
    }
  }
  printf("[client] stopped: %s\n", edge.lastError());
  return 0;
}

int main(int argc, char** argv) {
  HostClientOptions o;
  std::string provisionKey, hardwareId = "AA:BB:CC:DD:EE:01", keyFile = "build/edge.key";
  std::string otaDir, storeDir, codec = "json";
  bool mqtt = false;
  for (int i = 1; i < argc; ++i) {  // unknown flags are ignored (PORTING.md section 4)
    std::string a = argv[i];
    if (a == "--host" && i + 1 < argc) o.host = argv[++i];
    else if (a == "--port" && i + 1 < argc) o.port = atoi(argv[++i]);
    else if (a == "--key" && i + 1 < argc) o.key = argv[++i];
    else if (a == "--seconds" && i + 1 < argc) o.seconds = atoi(argv[++i]);
    else if (a == "--no-burst") o.burst = false;
    else if (a == "--provision" && i + 1 < argc) provisionKey = argv[++i];
    else if (a == "--hardware-id" && i + 1 < argc) hardwareId = argv[++i];
    else if (a == "--key-file" && i + 1 < argc) keyFile = argv[++i];
    else if (a == "--ota" && i + 1 < argc) otaDir = argv[++i];
    else if (a == "--mqtt") mqtt = true;  // MQTT over TCP (conformance server -mqtt -mqtt-tcp)
    else if (a == "--reliability") o.reliability = true;  // the conformance server's -reliability device
    else if (a == "--store" && i + 1 < argc) storeDir = argv[++i];
    else if (a == "--codec" && i + 1 < argc) codec = argv[++i];  // json (this file) or compact (host_lite.cpp)
    else if (a == "--compact-checks") o.compactChecks = true;
    else if (a == "--profile" && i + 1 < argc) o.profile = atoi(argv[++i]);
    else if (a == "--profile-hash" && i + 1 < argc) o.profileHash = argv[++i];
    else if (a == "--max-rx" && i + 1 < argc) o.maxRx = atoi(argv[++i]);
  }
  setvbuf(stdout, nullptr, _IONBF, 0);  // the server keeps the output in -client-log
  if (codec == "compact") {
    if (mqtt || !otaDir.empty() || !provisionKey.empty())
      printf("[client] --codec compact: the Lite build runs over the WebSocket with its key (no MQTT, OTA or provisioning)\n");
    return runLite(o);
  }
  if (codec != "json") {
    printf("[client] unknown codec %s (json or compact)\n", codec.c_str());
    return 2;
  }
  const std::string& host = o.host;
  const std::string& key = o.key;
  int port = o.port, seconds = o.seconds;
  bool burst = o.burst;
  if (!otaDir.empty()) return runOta(otaDir, host, port, key, seconds);
  if (o.reliability) return runReliability(host, port, key, mqtt, storeDir.empty() ? "build/rel-store" : storeDir, seconds);

  HostWsTransport wsTransport;
  HostMqttTransport mqttTransport;
  EdgeTransport& transport = mqtt ? static_cast<EdgeTransport&>(mqttTransport) : wsTransport;
  EdgeClient edge(transport);
  edge.setFirmwareVersion("host-demo-1.0");
  edge.setLogger([](const char* line) { printf("[client] %s\n", line); });

  bool relayOn = false;
  auto& relay = edge.device("relay1", "Living room switch");
  relay.command(
      "set_relay", HostSchemas::kSetRelay,
      "undoable",
      [&](JsonObject args, JsonObject result) {
        relayOn = args["on"].as<bool>();  // set, not toggle: safe to repeat
        result["relay"] = relayOn;
        printf("[client] set_relay on=%s\n", relayOn ? "true" : "false");
        return true;
      },
      "Turn the relay on or off");
  relay.event("button_pressed", HostSchemas::kButton);
  relay.state(HostSchemas::kRelayState);
  relay.onDesired([&](JsonObject desired, JsonObject) {
    if (desired["relay"].is<bool>()) relayOn = desired["relay"].as<bool>();  // apply; the library then reports it
    printf("[client] desired relay=%s\n", relayOn ? "true" : "false");
    return true;
  });
  if (o.compactChecks) {
    // Resource "types" of the codec checks (PORTING.md section 4), declared after relay1: echo, mixed, big.
    auto& types = edge.device("types", "Codec check commands");
    types.command("echo", HostSchemas::kEcho, "read_only", [](JsonObject args, JsonObject result) {
      // The full build does not check args against the schema; the closest it can answer to a missing required
      // field is an ack failed with invalid_args (the compact spec wants a refusal: see PORTING.md, C6).
      if (!args["b"].is<bool>()) {
        result["error"] = "invalid_args";
        return false;
      }
      for (JsonPair kv : args) result[kv.key()] = kv.value();
      return true;
    });
    types.command("mixed", HostSchemas::kMixed, "read_only", [](JsonObject, JsonObject result) {
      result["n"] = 1;
      result["note"] = "mixed";
      return true;
    });
    types.command("big", HostSchemas::kBig, "read_only", [](JsonObject args, JsonObject result) {
      // `bytes` characters, larger than the frame cap. ArduinoJson keeps strings up to 65,535 bytes, so they go in
      // pieces of 32 KB: "data", then "data_2", "data_3" (the result is never sent whole either way).
      size_t left = (size_t)(args["bytes"] | 0);
      for (int part = 1; left > 0; ++part) {
        size_t n = left < 32768 ? left : 32768;
        result[part == 1 ? std::string("data") : "data_" + std::to_string(part)] = std::string(n, 'x');
        left -= n;
      }
      return true;
    });
  }
  // --profile N: hello announces the profile instead of the capability document (the declarations stay, for
  // dispatch by name). 901 is the server's test profile; any other number goes with the hash given (or zeros).
  static EdgeProfileRef profile{0u, 1u, {0}};
  if (o.profile) {
    if (o.profile == 901) profile = Conformance901::kProfile;
    profile.number = (uint32_t)o.profile;
    if (o.profile == 902) parseHash8(Conformance901::kHash902, profile.hash);
    if (!o.profileHash.empty() && !parseHash8(o.profileHash, profile.hash)) {
      printf("[client] --profile-hash wants 16 hex characters\n");
      return 2;
    }
    edge.useProfile(profile);
  }
  if (o.maxRx > 0) edge.setMaxRx((uint32_t)o.maxRx);

  int presses = 0;
  bool burstDone = !burst;
  bool welcomed = false;
  edge.onStatus([&](EdgeStatus s, const char* d) {
    printf("[client] status %s %s\n", edgeStatusName(s), d);
    if (s == EdgeStatus::Ready) welcomed = true;
  });
  HostHttpClient http;
  HostFileKeyStore store(keyFile);
  if (!provisionKey.empty()) {
    edge.beginProvisioned(provisionKey.c_str(), hardwareId.c_str(), store, http, host.c_str(), (uint16_t)port);
  } else {
    edge.begin(key.c_str(), host.c_str(), (uint16_t)port);
  }

  auto start = std::chrono::steady_clock::now();
  while (!edge.stopped()) {
    edge.loop();
    if (welcomed) {
      welcomed = false;
      JsonDocument st;
      st["relay"] = relayOn;
      relay.report(st.as<JsonVariantConst>());
      JsonDocument p;
      p["count"] = ++presses;
      relay.emit("button_pressed", p.as<JsonVariantConst>());
      if (!burstDone) {
        burstDone = true;
        int sent = 0;
        for (int i = 0; i < 100; ++i) {
          p["count"] = ++presses;
          sent += relay.emit("button_pressed", p.as<JsonVariantConst>()).ok() ? 1 : 0;
        }
        printf("[client] burst: %d of 100 events kept in the outbox (%s)\n", sent, edge.lastError());
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (std::chrono::steady_clock::now() - start > std::chrono::seconds(seconds)) break;
  }
  printf("[client] stopped: %s\n", edge.stopped() ? edge.lastError() : "time limit");
  return 0;
}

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
// The device is demo_device.h (the same source on both builds). It exits after a "revoked" close, or after --seconds.
// With --ota DIR it runs the over-the-air checks instead (conformance server -ota): it trusts the published test key
// "a", keeps its "flash" and "NVS" in DIR, and on a restart builds a new client from DIR, like a board booting.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <chrono>
#include <fstream>
#include <map>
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
#include "demo_device.h"
#include "json_values.h"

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
              [&](const EdgeArgs&, EdgeResult& result) {
                st.add("began", currentId.c_str());
                st.bump("pulse");  // the action: one persistent count per execution
                st.add("did", currentId.c_str());
                result.set("pulses", st.count("pulse"));
                return true;
              },
              "Counts one execution", [] {
                EdgeCommandOptions o;
                o.delivery = "confirmed";
                return o;
              }());
  rel.command("count", R"({"type":"object"})", "read_only", [&](const EdgeArgs&, EdgeResult& result) {
    result.set("pulse", st.count("pulse"));
    result.set("slow", st.count("slow"));
    result.set("level", st.count("level"));
    return true;
  });
  rel.command("slow", R"({"type":"object","properties":{"ms":{"type":"integer"}}})", "undoable",
              [&](const EdgeArgs& args, EdgeResult& result) {
                int ms = (int)args.getInt("ms");
                std::this_thread::sleep_for(std::chrono::milliseconds(ms));
                st.bump("slow");
                result.set("slept_ms", ms);
                return true;
              });
  rel.command("level", R"({"type":"object","properties":{"level":{"type":"integer"}}})", "undoable",
              [&](const EdgeArgs& args, EdgeResult& result) {
                st.bump("level");
                if (args.has("level")) result.set("level", args.value("level"));
                return true;
              },
              nullptr, [] {
                EdgeCommandOptions o;
                o.delivery = "desired_state";
                return o;
              }());
  rel.command("emit_test",
              R"({"type":"object","properties":{"event":{"type":"string"},"n":{"type":"integer"},"bytes":{"type":"integer"},"pump":{"type":"boolean"}},"required":["event"]})",
              "undoable", [&](const EdgeArgs& args, EdgeResult& result) {
                char ev[32];
                args.getString("event").copy(ev, sizeof ev);
                int n = (int)args.getInt("n", 1);
                int bytes = (int)args.getInt("bytes");
                bool pump = args.getBool("pump");
                std::map<const char*, int> counts;
                for (int i = 0; i < n; ++i) {
                  EdgeFields<4096> p;
                  p.set("i", i);
                  if (bytes > 0) p.set("pad", std::string((size_t)bytes, 'x').c_str());
                  ++counts[rel.emit(ev, p).name()];  // name() is a literal: its pointer stays valid
                  if (pump) {
                    edge.loop();  // a handler may keep the network going; no other command runs meanwhile
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                  }
                }
                EdgeFields<512> outcomes;
                for (auto& kv : counts) outcomes.set(kv.first, kv.second);
                result.set("outcomes", outcomes);
                return true;
              });
  rel.command("status", R"({"type":"object"})", "read_only", [&](const EdgeArgs&, EdgeResult& result) {
    static JsonDocument health;  // static: the values keep pointers to its names
    health.clear();
    JsonDocument storage;
    deserializeJson(storage, edge.storageHealthJson());
    health["storage"] = storage;
    fillJson(result, health.as<JsonVariantConst>());
    result.set("boot", edge.boot());
    result.set("generation", edge.generation());
    result.set("outbox_ram", (unsigned)edge.outboxRam());
    result.set("outbox_persistent", (unsigned)edge.outboxPersistent());
    result.set("budget_left", edge.budgetLeft());
    result.set("journal_id", edge.journalId());
    return true;
  });
  rel.command("store_fault", R"({"type":"object","properties":{"fail":{"type":"boolean"}}})", "undoable",
              [&](const EdgeArgs& args, EdgeResult& result) {
                store.failWrites = args.getBool("fail");
                result.set("fail", store.failWrites);
                return true;
              });
  rel.command("gen", R"({"type":"object","properties":{"tick_ms":{"type":"integer"},"door_ms":{"type":"integer"}}})",
              "undoable", [&](const EdgeArgs& args, EdgeResult& result) {
                tickMs = (uint32_t)args.getUint("tick_ms");
                doorMs = (uint32_t)args.getUint("door_ms");
                lastTick = lastDoor = transport.millis();
                result.set("tick_ms", tickMs);
                result.set("door_ms", doorMs);
                return true;
              });
  rel.command("restart", R"({"type":"object"})", "undoable", [&](const EdgeArgs&, EdgeResult&) {
    exitCode = 3;
    return true;
  });
  rel.command("factory_reset", R"({"type":"object"})", "final", [&](const EdgeArgs&, EdgeResult&) {
    exitCode = 4;  // the store is wiped after the ack has gone out
    return true;
  });
  rel.command("resolver", R"({"type":"object","properties":{"mode":{"type":"string"}}})", "undoable",
              [&](const EdgeArgs& args, EdgeResult& result) {
                char mode[16];
                st.d["resolver"] = args.has("mode") ? args.getString("mode").copy(mode, sizeof mode) : "off";
                st.save();
                result.set("mode", st.d["resolver"].as<const char*>());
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
    edge.onInterrupted([&](const EdgeInterrupted& in, EdgeResult& result) {
      if (st.has("did", in.id)) return result.set("resolved_by", "counter"), EdgeVerdict::Done;
      result.fail(st.has("began", in.id) ? "partial" : "not_started");
      return EdgeVerdict::Failed;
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
  if (!otaDir.empty()) return runOta(otaDir, host, port, key, seconds);
  if (o.reliability) return runReliability(host, port, key, mqtt, storeDir.empty() ? "build/rel-store" : storeDir, seconds);

  HostWsTransport wsTransport;
  HostMqttTransport mqttTransport;
  EdgeTransport& transport = mqtt ? static_cast<EdgeTransport&>(mqttTransport) : wsTransport;
  EdgeClient edge(transport);
  edge.setFirmwareVersion("host-demo-1.0");
  HostHttpClient http;
  HostFileKeyStore store(keyFile);
  return runDemo(edge, o, [&] {
    if (provisionKey.empty()) edge.begin(key.c_str(), host.c_str(), (uint16_t)port);
    else edge.beginProvisioned(provisionKey.c_str(), hardwareId.c_str(), store, http, host.c_str(), (uint16_t)port);
  });
}

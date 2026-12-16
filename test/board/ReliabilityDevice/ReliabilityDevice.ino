// The conformance server's -reliability test device (RC1-RC10) on a board: the same resource "rel" as
// test/host/host_client.cpp --reliability, with the journal, the outbox and the test state on LittleFS. A board restart
// takes the place of the host runner's process restart: "restart", "factory_reset" and a crash at a fault point call
// ESP.restart(), and the board comes back with its store.
//   ESP8266 (NodeMCU) and ESP32. Build with EDGE_TEST_HOOKS (the fault points) and the test server's address:
//   arduino-cli compile --fqbn esp8266:esp8266:nodemcuv2 --library . \
//     --build-property "compiler.cpp.extra_flags=-DEDGE_TEST_HOOKS -include /path/to/board-test.h" \
//     test/board/ReliabilityDevice
//   where board-test.h defines WIFI_SSID, WIFI_PASS and EDGE_TEST_SERVER ("192.168.1.10"; plain ws:// on port 8787).
// The first boot of a new build wipes the store and the test state (the host runner deletes them before a run);
// type w in the serial monitor to do it again. Run the server with: go run . -reliability -quick -addr 0.0.0.0:8787
#if defined(ARDUINO_ARCH_ESP8266)
#include <ESP8266WiFi.h>
#else
#include <WiFi.h>
#endif
#include <LittleFS.h>
#include <AgentRuntimeEdge.h>
#include <edge/EdgeJsonValues.h>

#include <map>

#ifndef EDGE_TEST_HOOKS
#error "build with -DEDGE_TEST_HOOKS (see the top of this file)"
#endif
#if !defined(WIFI_SSID) || !defined(WIFI_PASS) || !defined(EDGE_TEST_SERVER)
#error "define WIFI_SSID, WIFI_PASS and EDGE_TEST_SERVER (see the top of this file)"
#endif

static const char* kStateFile = "/rel.state";
static const char* kBuildFile = "/rel.build";

// EdgeFileStore that can be made to fail every write (the store_fault command).
class FaultyFileStore : public EdgeFileStore {
 public:
  using EdgeFileStore::EdgeFileStore;
  bool failWrites = false;
  bool saveHeader(const std::string& d) override { return !failWrites && EdgeFileStore::saveHeader(d); }
  bool saveSlot(Area a, uint8_t s, const std::string& d) override {
    return !failWrites && EdgeFileStore::saveSlot(a, s, d);
  }
  bool eraseSlot(Area a, uint8_t s) override { return !failWrites && EdgeFileStore::eraseSlot(a, s); }
  bool saveCounter(Counter c, uint32_t v) override { return !failWrites && EdgeFileStore::saveCounter(c, v); }
};

// Execution counts, began/did marks per command id (for the resolver) and the resolver mode, kept across restarts.
struct TestState {
  JsonDocument d;
  void load() {
    File f = LittleFS.open(kStateFile, "r");
    if (!f || deserializeJson(d, f)) d.to<JsonObject>();
    if (f) f.close();
  }
  void save() {
    File f = LittleFS.open("/rel.state.tmp", "w");
    serializeJson(d, f);
    f.close();
    LittleFS.rename("/rel.state.tmp", kStateFile);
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
    // Keep the lists short on a small board: the resolver only asks about recent commands.
    while (d[list].size() >= 24) d[list].remove(0);
    d[list].add(id);
    save();
  }
};

AgentRuntimeEdge edge;
FaultyFileStore store(LittleFS, "/rel-store");
TestState st;
EdgeResource* rel;
int restartAfter = -1;  // >= 0: restart after the ack went out (3 restart, 4 factory reset)
uint32_t tickMs = 0, doorMs = 0, lastTick = 0, lastDoor = 0;
std::string currentId;

void wipeAll() {
  store.open();
  store.wipe();
  LittleFS.remove(kStateFile);
}

void heap(const char* when) {
#if defined(ARDUINO_ARCH_ESP8266)
  Serial.printf("rel: %s: free heap %u, largest block %u\n", when, ESP.getFreeHeap(), ESP.getMaxFreeBlockSize());
#else
  Serial.printf("rel: %s: free heap %u, largest block %u\n", when, ESP.getFreeHeap(), ESP.getMaxAllocHeap());
#endif
}

void setup() {
  Serial.begin(115200);
  Serial.println();
  LittleFS.begin();
  // A new build starts from an empty store, as the host runner does before every run.
  String build = String(__DATE__) + " " + __TIME__;
  File bf = LittleFS.open(kBuildFile, "r");
  String seen = bf ? bf.readString() : String();
  if (bf) bf.close();
  if (seen != build) {
    wipeAll();
    bf = LittleFS.open(kBuildFile, "w");
    bf.print(build);
    bf.close();
    Serial.println("rel: new build: store and test state wiped");
  }
  st.load();
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  while (WiFi.status() != WL_CONNECTED) delay(100);
  Serial.printf("rel: wifi %s\n", WiFi.localIP().toString().c_str());

  edge.setFirmwareVersion("board-reliability-1.0");
  edge.setLogger([](const char* line) { Serial.printf("[client] %s\n", line); });
  edge.onStatus([](EdgeStatus s, const char* d) {
    Serial.printf("[client] status %s %s\n", edgeStatusName(s), d);
    if (s == EdgeStatus::Ready) heap("ready");
  });
  edge.useStore(store);
  edge.setJournalSlots(4);
  edge.setOutboxCapacity(32, 8 * 1024, 16);

  rel = &edge.device("rel", "Reliability test device");
  EdgeCommandOptions confirmed;
  confirmed.delivery = "confirmed";
  rel->command("pulse", R"({"type":"object","properties":{"fault":{"type":"string"},"level":{}}})", "final",
               [](const EdgeArgs&, EdgeResult& result) {
                 st.add("began", currentId.c_str());
                 st.bump("pulse");
                 st.add("did", currentId.c_str());
                 result.set("pulses", st.count("pulse"));
                 return true;
               },
               "Counts one execution", confirmed);
  rel->command("count", R"({"type":"object"})", "read_only", [](const EdgeArgs&, EdgeResult& result) {
    result.set("pulse", st.count("pulse"));
    result.set("slow", st.count("slow"));
    result.set("level", st.count("level"));
    return true;
  });
  rel->command("slow", R"({"type":"object","properties":{"ms":{"type":"integer"}}})", "undoable",
               [](const EdgeArgs& args, EdgeResult& result) {
                 int ms = (int)args.getInt("ms");
                 delay(ms);
                 st.bump("slow");
                 result.set("slept_ms", ms);
                 return true;
               });
  EdgeCommandOptions desired;
  desired.delivery = "desired_state";
  rel->command("level", R"({"type":"object","properties":{"level":{"type":"integer"}}})", "undoable",
               [](const EdgeArgs& args, EdgeResult& result) {
                 st.bump("level");
                 result.set("level", (long long)args.getInt("level"));
                 return true;
               },
               nullptr, desired);
  rel->command("emit_test",
               R"({"type":"object","properties":{"event":{"type":"string"},"n":{"type":"integer"},"bytes":{"type":"integer"},"pump":{"type":"boolean"}},"required":["event"]})",
               "undoable", [](const EdgeArgs& args, EdgeResult& result) {
                 char ev[32];
                 args.getString("event").copy(ev, sizeof ev);
                 int n = (int)args.getInt("n", 1);
                 int bytes = (int)args.getInt("bytes");
                 bool pump = args.getBool("pump");
                 std::map<const char*, int> counts;  // by EdgeEmit::name(), a literal
                 for (int i = 0; i < n; ++i) {
                   EdgeResult p;  // grows with the payload
                   p.set("i", i);
                   if (bytes > 0) p.set("pad", std::string((size_t)bytes, 'x').c_str());
                   ++counts[rel->emit(ev, p).name()];
                   if (pump) {
                     edge.loop();
                     delay(2);
                   }
                 }
                 EdgeFields<256> outcomes;
                 for (auto& kv : counts) outcomes.set(kv.first, kv.second);
                 result.set("outcomes", outcomes);
                 return true;
               });
  rel->command("status", R"({"type":"object"})", "read_only", [](const EdgeArgs&, EdgeResult& result) {
    // The health document as a nested value.
    JsonDocument h;
    deserializeJson(h, edge.storageHealthJson());
    result.set("storage", EdgeArgs(edgecodec::Map(h, nullptr, nullptr, nullptr)));
    result.set("boot", edge.boot());
    result.set("generation", edge.generation());
    result.set("outbox_ram", (unsigned)edge.outboxRam());
    result.set("outbox_persistent", (unsigned)edge.outboxPersistent());
    result.set("budget_left", edge.budgetLeft());
    result.set("journal_id", edge.journalId());
    return true;
  });
  rel->command("store_fault", R"({"type":"object","properties":{"fail":{"type":"boolean"}}})", "undoable",
               [](const EdgeArgs& args, EdgeResult& result) {
                 store.failWrites = args.getBool("fail");
                 result.set("fail", store.failWrites);
                 return true;
               });
  rel->command("gen", R"({"type":"object","properties":{"tick_ms":{"type":"integer"},"door_ms":{"type":"integer"}}})",
               "undoable", [](const EdgeArgs& args, EdgeResult& result) {
                 tickMs = (uint32_t)args.getUint("tick_ms");
                 doorMs = (uint32_t)args.getUint("door_ms");
                 lastTick = lastDoor = millis();
                 result.set("tick_ms", tickMs);
                 result.set("door_ms", doorMs);
                 return true;
               });
  rel->command("restart", R"({"type":"object"})", "undoable", [](const EdgeArgs&, EdgeResult&) {
    restartAfter = 3;
    return true;
  });
  rel->command("factory_reset", R"({"type":"object"})", "final", [](const EdgeArgs&, EdgeResult&) {
    restartAfter = 4;  // the store is wiped after the ack has gone out
    return true;
  });
  rel->command("resolver", R"({"type":"object","properties":{"mode":{"type":"string"}}})", "undoable",
               [](const EdgeArgs& args, EdgeResult& result) {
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
  rel->event("tick").event("note", nullptr, nullptr, note).event("door", nullptr, nullptr, persist);
  rel->event("alarm", nullptr, nullptr, alarm);

  if (String(st.d["resolver"] | "off") == "counter") {
    edge.onInterrupted([](const EdgeInterrupted& in, EdgeResult& result) {
      if (st.has("did", in.id)) return result.set("resolved_by", "counter"), EdgeVerdict::Done;
      result.fail(st.has("began", in.id) ? "partial" : "not_started");
      return EdgeVerdict::Failed;
    });
  }
  // Fault points 3-7 of journal-tracked commands (reliability spec 12.1): crash = restart the board at once.
  edge.onTestFault([](int point, JsonObjectConst frame) {
    currentId = frame["id"] | "";
    std::string f = frame["args"]["fault"] | "";
    if (f.empty() || atoi(f.c_str()) != point) return false;
    bool crash = f.find("crash") != std::string::npos;
    Serial.printf("[client] fault %s at boundary %d of %s\n", crash ? "crash" : "drop", point, currentId.c_str());
    if (crash) {
      Serial.flush();
      ESP.restart();
    }
    return true;
  });

  edge.transport().useTls(false);
  edge.begin("are_ep_conformance_localtest", EDGE_TEST_SERVER, 8787);
  Serial.printf("[client] boot %u, generation %u, journal %s\n", (unsigned)edge.boot(), (unsigned)edge.generation(),
                edge.journalId());
  heap("setup done");
}

void loop() {
  edge.loop();
  uint32_t now = millis();
  if (tickMs && now - lastTick >= tickMs) {
    lastTick = now;
    rel->emit("tick");
  }
  if (doorMs && now - lastDoor >= doorMs) {
    lastDoor = now;
    rel->emit("door");
  }
  if (restartAfter >= 0) {
    for (int i = 0; i < 20; ++i) {  // let the ack go out
      edge.loop();
      delay(5);
    }
    if (restartAfter == 4) {
      store.wipe();
      Serial.println("[client] factory reset: store wiped");
    }
    Serial.printf("[client] restarting (%d)\n", restartAfter);
    Serial.flush();
    edge.end();
    ESP.restart();
  }
  int c = Serial.read();
  if (c == 'w') {
    wipeAll();
    Serial.println("rel: store and test state wiped; restarting");
    Serial.flush();
    ESP.restart();
  }
  if (c == 'h') heap("now");
  delay(2);
}

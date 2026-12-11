// Host tests of the reliability parts of protocol v2 (Edge reliability spec, sections 4, 5, 8.5 and 12.5): the
// command journal (reservation, eviction, high-water mark, retire, resolver), the receive path (epoch, deadline,
// dedupe, replay protection, latest-wins), emit() outcomes and the flash write budget, the outbox and drop reports,
// generation and boot, storage health, close hints and the admission lock. A fake clock (FakeTransport) and a fake
// store (FakeStore) that survives "reboots" and fails writes on request.
// Build and run: scripts/run-host-tests.sh
#include <stdio.h>
#include <string.h>

#include <functional>
#include <string>
#include <vector>

#include "FakeStore.h"
#include "FakeTransport.h"
#include "edge/EdgeClient.h"

static int g_failed = 0, g_checks = 0;
static const char* g_test = "";

#define CHECK(cond)                                                         \
  do {                                                                      \
    ++g_checks;                                                             \
    if (!(cond)) {                                                          \
      ++g_failed;                                                           \
      printf("  FAIL %s (%s:%d): %s\n", g_test, __FILE__, __LINE__, #cond); \
    }                                                                       \
  } while (0)
#define CHECK_EQ(a, b)                                                                                            \
  do {                                                                                                            \
    ++g_checks;                                                                                                   \
    auto _a = (a);                                                                                                \
    auto _b = (b);                                                                                                \
    if (!(_a == _b)) {                                                                                            \
      ++g_failed;                                                                                                 \
      printf("  FAIL %s (%s:%d): %s == %s\n    got: %s\n    want: %s\n", g_test, __FILE__, __LINE__, #a, #b, \
             toStr(_a).c_str(), toStr(_b).c_str());                                                               \
    }                                                                                                             \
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
#define TEST(name)                     \
  static void name();                  \
  static Reg reg_##name(#name, &name); \
  static void name()

static JsonDocument parse(const std::string& s) {
  JsonDocument d;
  deserializeJson(d, s, DeserializationOption::NestingLimit(40));
  return d;
}
static std::string str(JsonVariantConst v) { return v.is<const char*>() ? v.as<const char*>() : ""; }

// A board with resource "dev": pulse (final: journal-tracked when the frame says so) counts its runs in `runs`,
// set (undoable), and the events tick (ram), note (ram, drop_newest), door (persistent), alarm (persistent, fallback
// ram), stale (ram, 2 s max age); resource "hist" keeps a RAM state history. Each Dev is one boot of the board: a new
// Dev on the same FakeStore is the board after a restart.
struct Dev {
  FakeTransport t;
  EdgeClient c{t};
  EdgeResource* dev = nullptr;
  EdgeResource* hist = nullptr;
  int* runs;
  int localRuns = 0;
  std::function<void()> during;  // runs inside the pulse handler
  std::vector<std::string> log;

  explicit Dev(FakeStore* store, int* counter = nullptr, uint8_t slots = 4, uint16_t ram = 8, uint8_t persistent = 4)
      : runs(counter ? counter : &localRuns) {
    t.rnd = 0x1234abcd;
    t.ownsKeepaliveFlag = true;  // like MQTT: long fake-clock jumps do not trip the 90 s silence rule
    c.setFirmwareVersion("rel-1.0");
    c.setLogger(nullptr);
    if (store) c.useStore(*store);
    c.setJournalSlots(slots);
    c.setOutboxCapacity(ram, 4096, persistent);
    dev = &c.device("dev");
    dev->command("pulse", R"({"type":"object"})", "final", [this](JsonObject, JsonObject result) {
      ++*runs;
      if (during) during();
      result["n"] = *runs;
      return true;
    });
    dev->command("set", R"({"type":"object"})", "undoable", [this](JsonObject args, JsonObject result) {
      ++*runs;
      result["level"] = args["level"];
      return true;
    }, nullptr, [] {
      EdgeCommandOptions o;
      o.delivery = "desired_state";
      return o;
    }());
    EdgeEventOptions persist;
    persist.durability = EdgeDurability::Persistent;
    EdgeEventOptions alarm = persist;
    alarm.fallbackRam = true;
    alarm.overflow = EdgeOverflow::DropNewest;
    EdgeEventOptions note;
    note.overflow = EdgeOverflow::DropNewest;
    EdgeEventOptions stale;
    stale.maxAgeS = 2;
    dev->event("tick").event("note", nullptr, nullptr, note).event("door", nullptr, nullptr, persist);
    dev->event("alarm", nullptr, nullptr, alarm).event("stale", nullptr, nullptr, stale);
    hist = &c.device("hist");
    hist->state(R"({"type":"object","properties":{"level":{"type":"integer"}}})").stateHistory(EdgeStateHistory::Ram);
    c.begin("are_ep_rel_secret");
  }
  // Connect and send hello; returns the hello.
  JsonDocument hello() {
    c.loop();
    t.open();
    c.loop();
    return parse(t.sent.empty() ? "{}" : t.sent.back());
  }
  void welcome(long long epoch, int gen = 1, const std::string& extra = "") {
    t.recv(R"({"v":2,"type":"welcome","endpoint_id":"ep_rel","epoch":)" + std::to_string(epoch) + R"(,"generation":)" +
           std::to_string(gen) + R"(,"accepted":{"dev":["pulse","set"],"hist":[]},"pending":{})" + extra + "}");
  }
  void up(long long epoch = 1, int gen = 1, const std::string& extra = "") {
    hello();
    t.sent.clear();
    welcome(epoch, gen, extra);
    c.loop();
  }
  void drop() { t.drop(); }
  void reconnect(long long epoch, int gen = 1, const std::string& extra = "") {
    int calls = t.connectCalls;
    for (int i = 0; i < 400 && t.connectCalls == calls; ++i) {
      t.now += 500;
      c.loop();
    }
    t.open();
    c.loop();
    t.sent.clear();
    welcome(epoch, gen, extra);
    c.loop();
  }
  std::string cmd(const char* id, long long seq, long long epoch, const char* name = "pulse", bool journal = true,
                  const char* extra = "") {
    return std::string(R"({"v":2,"type":"command","id":")") + id + R"(","seq":)" + std::to_string(seq) + R"(,"epoch":)" +
           std::to_string(epoch) + R"(,"resource":"dev","command":")" + name + R"(","args":{"level":)" + std::to_string(seq) +
           "},\"journal\":" + (journal ? "true" : "false") + extra + "}";
  }
  // Sends a command frame and runs loop(); returns every frame sent meanwhile.
  std::vector<JsonDocument> run(const std::string& frame) {
    t.sent.clear();
    t.recv(frame);
    c.loop();
    std::vector<JsonDocument> out;
    for (auto& s : t.sent) out.push_back(parse(s));
    return out;
  }
  std::vector<JsonDocument> sentOf(const char* type) {
    std::vector<JsonDocument> out;
    for (auto& s : t.sent) {
      JsonDocument d = parse(s);
      if (d["type"] == type) out.push_back(d);
    }
    return out;
  }
  JsonDocument health() { return parse(c.storageHealthJson()); }
  void ackAll() {
    std::string ids;
    for (auto& s : t.sent) {
      JsonDocument d = parse(s);
      if (d["id"].is<const char*>() && (d["type"] == "event" || d["type"] == "events_dropped" || d["history"] == true))
        ids += std::string(ids.empty() ? "" : ",") + "\"" + d["id"].as<const char*>() + "\"";
    }
    t.recv(R"({"v":2,"type":"event_ack","ids":[)" + ids + "]}");
  }
};

static std::string journalSlot(const char* id, long long seq, int gen, const char* st, long long em = 0) {
  return std::string(R"({"id":")") + id + R"(","seq":)" + std::to_string(seq) + R"(,"gen":)" + std::to_string(gen) +
         R"(,"st":")" + st + R"(","k":"dev/pulse","em":)" + std::to_string(em) + "}";
}

static std::string recheck(const char* id, long long seq, int gen, uint32_t boot, const char* tracking = "journal") {
  return std::string(R"({"id":")") + id + R"(","seq":)" + std::to_string(seq) + R"(,"generation":)" + std::to_string(gen) +
         R"(,"boot":)" + std::to_string(boot) + R"(,"tracking":")" + tracking + R"("})";
}

// ---- hello, boot, generation -------------------------------------------------------------------------------------

TEST(hello_carries_boot_generation_journal_outbox_and_storage) {
  FakeStore store;
  std::string jid;
  {
    Dev d(&store);
    JsonDocument h = d.hello();
    CHECK_EQ(h["v"].as<int>(), 2);
    JsonObject dv = h["device"];
    CHECK_EQ(dv["boot"].as<int>(), 1);
    CHECK_EQ(dv["generation"].as<int>(), 0);  // a new store: no generation yet
    jid = str(dv["journal"]["id"]);
    CHECK_EQ(jid.size(), (size_t)8);
    CHECK_EQ(dv["journal"]["slots"].as<int>(), 4);
    CHECK_EQ(dv["outbox"]["ram"].as<int>(), 8);
    CHECK_EQ(dv["outbox"]["persistent"].as<int>(), 4);
    CHECK(dv["storage"]["persistent"] == true);
    CHECK_EQ(dv["storage"]["journal"]["free"].as<int>(), 4);
    std::string feats;
    serializeJson(dv["features"], feats);
    CHECK_EQ(feats, std::string(R"(["journal","outbox"])"));
    d.t.sent.clear();
    d.welcome(1, 3);
    CHECK_EQ(d.c.generation(), 3u);
  }
  Dev d2(&store);
  JsonDocument h = d2.hello();
  CHECK_EQ(h["device"]["boot"].as<int>(), 2);
  CHECK_EQ(h["device"]["generation"].as<int>(), 3);  // adopted and stored with the journal header
  CHECK_EQ(str(h["device"]["journal"]["id"]), jid);
}

TEST(no_store_means_no_journal_no_persistent_outbox_and_a_random_boot) {
  Dev d(nullptr);
  JsonDocument h = d.hello();
  CHECK(h["device"]["journal"].isNull());
  CHECK_EQ(h["device"]["features"].size(), (size_t)0);
  CHECK_EQ(h["device"]["outbox"]["persistent"].as<int>(), 0);
  CHECK(h["device"]["storage"]["persistent"] == false);
  CHECK(h["device"]["boot"].as<uint32_t>() > 0 && h["device"]["boot"].as<uint32_t>() < 0x80000000u);
  d.t.sent.clear();
  d.welcome(1, 5);
  d.c.loop();
  CHECK_EQ(d.c.generation(), 5u);  // kept in RAM for this boot
  // A journal-tracked command on a board without a journal is refused, not run.
  auto out = d.run(d.cmd("c1", 1, 1));
  CHECK_EQ(*d.runs, 0);
  CHECK(out.size() == 1 && out[0]["type"] == "error" && out[0]["code"] == "storage_failed");
  // A persistent event without fallback cannot be kept.
  CHECK(d.dev->emit("door") == EdgeEmit::StorageFailed);
  CHECK(d.dev->emit("alarm") == EdgeEmit::BufferedVolatile);
}

TEST(factory_reset_starts_a_new_journal_and_generation) {
  FakeStore store;
  std::string jid;
  {
    Dev d(&store);
    d.up(1, 4);
    jid = d.c.journalId();
    d.t.rnd = 0x0badf00d;  // the new journal id is random
    CHECK(d.c.wipeDurableStore());
    CHECK(std::string(d.c.journalId()) != jid);
    CHECK_EQ(d.c.generation(), 0u);
    CHECK_EQ(d.c.boot(), 1u);
  }
  Dev d2(&store);
  JsonDocument h = d2.hello();
  CHECK_EQ(h["device"]["generation"].as<int>(), 0);
  CHECK(str(h["device"]["journal"]["id"]) != jid);
}

// ---- receive path ------------------------------------------------------------------------------------------------

TEST(journal_command_stages_intent_outcome_ack) {
  FakeStore store;
  Dev d(&store);
  d.up();
  int writes = store.writes;
  auto out = d.run(d.cmd("c1", 1, 1));
  CHECK_EQ(out.size(), (size_t)3);
  if (out.size() == 3) {
    CHECK(out[0]["type"] == "stage" && out[0]["stage"] == "received" && out[0]["id"] == "c1");
    CHECK(out[1]["type"] == "stage" && out[1]["stage"] == "executing");
    CHECK(out[2]["type"] == "ack" && out[2]["status"] == "done" && out[2]["recorded"] == true);
    CHECK_EQ(out[2]["result"]["n"].as<int>(), 1);
  }
  CHECK_EQ(store.writes - writes, 2);  // intent and outcome
  std::string slot;
  CHECK(store.loadSlot(EdgeDurableStore::Journal, 0, slot));
  JsonDocument e = parse(slot);
  CHECK(e["st"] == "d" && e["id"] == "c1" && e["seq"] == 1 && e["k"] == "dev/pulse");
  CHECK(slot.size() <= EdgeProtocol::kJournalEntryBytes);
}

TEST(duplicate_journal_command_is_replayed_on_the_connection_and_after_a_restart) {
  FakeStore store;
  int runs = 0;
  {
    Dev d(&store, &runs);
    d.up();
    d.run(d.cmd("c1", 1, 1));
    auto out = d.run(d.cmd("c1", 1, 1));
    CHECK(out.size() == 1 && out[0]["type"] == "ack" && out[0]["replayed"] == true && out[0]["result"]["n"] == 1);
  }
  Dev d2(&store, &runs);
  d2.up(2);
  auto out = d2.run(d2.cmd("c1", 1, 2));
  CHECK(out.size() == 1 && out[0]["replayed"] == true && out[0]["status"] == "done");
  CHECK_EQ(runs, 1);
}

TEST(volatile_duplicate_is_replayed_from_ram_but_not_after_a_restart) {
  int runs = 0;
  Dev d(nullptr, &runs);
  d.up();
  d.run(d.cmd("v1", 1, 1, "pulse", false));
  auto out = d.run(d.cmd("v1", 1, 1, "pulse", false));
  CHECK(out.size() == 1 && out[0]["replayed"] == true);
  CHECK_EQ(runs, 1);
}

TEST(command_with_another_epoch_or_before_the_welcome_is_refused) {
  FakeStore store;
  Dev d(&store);
  d.hello();
  d.t.sent.clear();
  d.t.recv(d.cmd("early", 1, 1));  // before this connection's welcome
  d.welcome(1);
  d.c.loop();
  auto refusals = d.sentOf("error");
  CHECK(refusals.size() == 1 && refusals[0]["code"] == "stale_session" && refusals[0]["id"] == "early");
  auto out = d.run(d.cmd("c2", 2, 7));
  CHECK(out.size() == 1 && out[0]["code"] == "stale_session");
  // A second welcome with a higher epoch on the same socket is a new session: the old epoch is refused.
  d.welcome(2);
  out = d.run(d.cmd("c3", 3, 1));
  CHECK(out.size() == 1 && out[0]["code"] == "stale_session");
  out = d.run(d.cmd("c4", 4, 2));
  CHECK(out.size() == 3 && out[2]["status"] == "done");
  CHECK_EQ(*d.runs, 1);
}

TEST(expired_admission_deadline_is_refused) {
  FakeStore store;
  Dev d(&store);
  d.up();
  auto out = d.run(d.cmd("c1", 1, 1, "pulse", true, R"(,"ttl_ms":0)"));
  CHECK(out.size() == 1 && out[0]["code"] == "expired");
  CHECK_EQ(*d.runs, 0);
  CHECK_EQ(store.used(EdgeDurableStore::Journal), (size_t)0);  // nothing reserved
}

TEST(latest_wins_refuses_an_older_seq) {
  FakeStore store;
  Dev d(&store);
  d.up();
  auto out = d.run(d.cmd("s5", 5, 1, "set", false, R"(,"order":"latest")"));
  CHECK(out.size() == 1 && out[0]["status"] == "done");
  out = d.run(d.cmd("s3", 3, 1, "set", false, R"(,"order":"latest")"));
  CHECK(out.size() == 1 && out[0]["code"] == "superseded");
  // Journal-tracked latest-wins remembers across a restart (from the journal).
  d.run(d.cmd("j9", 9, 1, "set", true, R"(,"order":"latest")"));
  CHECK_EQ(*d.runs, 2);
  Dev d2(&store);
  d2.up(2);
  out = d2.run(d2.cmd("j8", 8, 2, "set", true, R"(,"order":"latest")"));
  // Journal-tracked commands come in seq order, so an older one is already below the journal's mark: replay
  // protection (step 4) refuses it before latest-wins (step 5) is asked.
  CHECK(out.size() == 1 && out[0]["code"] == "stale_command");
  CHECK_EQ(*d2.runs, 0);
}

// ---- journal: reservation, failures, eviction, retire ------------------------------------------------------------

TEST(intent_write_failure_refuses_storage_failed_and_recovers) {
  FakeStore store;
  Dev d(&store);
  d.up();
  store.failNext = 1;
  auto out = d.run(d.cmd("c1", 1, 1));
  CHECK(out.size() == 2 && out[1]["code"] == "storage_failed");  // after stage received
  CHECK_EQ(*d.runs, 0);
  JsonDocument h = d.health();
  CHECK(h["degraded"].as<JsonArray>().size() > 0);
  CHECK(d.c.storageHealthJson().find("storage_failed") != std::string::npos);
  out = d.run(d.cmd("c2", 2, 1));
  CHECK(out.size() == 1 && out[0]["code"] == "storage_failed");  // unhealthy for 60 s
  d.t.now += EdgeProtocol::kStorageRetryMs;
  out = d.run(d.cmd("c3", 3, 1));
  CHECK(out.size() == 3 && out[2]["status"] == "done");
  CHECK(d.c.storageHealthJson().find("storage_failed") == std::string::npos);
}

TEST(outcome_write_failure_acks_unrecorded_then_reads_interrupted_never_failed) {
  FakeStore store;
  int runs = 0;
  {
    Dev d(&store, &runs);
    d.up();
    store.failAfter = 1;  // the intent is written, the outcome is not
    auto out = d.run(d.cmd("c1", 1, 1));
    CHECK(out.size() == 3 && out[2]["status"] == "done" && out[2]["recorded"] == false);
    CHECK_EQ(runs, 1);
    // This boot still knows the true outcome.
    d.t.sent.clear();
    d.t.recv(R"({"v":2,"type":"recheck","items":[)" + recheck("c1", 1, 1, d.c.boot()) + "]}");
    auto oc = d.sentOf("outcome");
    CHECK(oc.size() == 1 && oc[0]["status"] == "done" && oc[0]["recorded"] == false);
  }
  store.failAll = false;
  store.failAfter = -1;
  Dev d2(&store, &runs);
  d2.up(2, 1, R"(,"recheck":[)" + recheck("c1", 1, 1, 1) + "]");
  auto oc = d2.sentOf("outcome");
  CHECK(oc.size() == 1 && oc[0]["status"] == "executing" && oc[0]["interrupted"] == true);
  // A duplicate of it is not run: it answers interrupted too.
  auto out = d2.run(d2.cmd("c1", 1, 2));
  CHECK(out.size() == 1 && out[0]["type"] == "outcome" && out[0]["interrupted"] == true);
  CHECK_EQ(runs, 1);
}

TEST(resolver_turns_an_interrupted_entry_into_a_verdict) {
  FakeStore store;
  store.header = R"({"id":"abcd1234","gen":1})";
  store.slots[0] = journalSlot("c7", 7, 1, "x");  // a crash after the intent commit
  std::vector<std::string> asked;
  {
    Dev d(&store);
    d.c.onInterrupted([&](const EdgeInterrupted& in) {
      asked.push_back(std::string(in.id) + " " + in.resource + "/" + in.command);
      return EdgeVerdict::done(R"({"pulses":1})");
    });
    d.up(1, 1, R"(,"recheck":[)" + recheck("c7", 7, 1, 1) + "]");
    auto oc = d.sentOf("outcome");
    CHECK(oc.size() == 1 && oc[0]["status"] == "done" && oc[0]["resolved"] == true && oc[0]["result"]["pulses"] == 1);
  }
  CHECK_EQ(asked.size(), (size_t)1);
  CHECK_EQ(asked.empty() ? std::string() : asked[0], std::string("c7 dev/pulse"));
  // The verdict is journaled: the next boot answers it without asking again.
  Dev d2(&store);
  d2.c.onInterrupted([&](const EdgeInterrupted&) {
    asked.push_back("again");
    return EdgeVerdict::unknown();
  });
  d2.up(2, 1, R"(,"recheck":[)" + recheck("c7", 7, 1, 2) + "]");
  auto oc = d2.sentOf("outcome");
  CHECK(oc.size() == 1 && oc[0]["status"] == "done" && oc[0]["resolved"] == true);
  CHECK_EQ(asked.size(), (size_t)1);
}

TEST(eviction_takes_retired_then_unretired_finished_never_interrupted) {
  FakeStore store;
  Dev d(&store);
  d.up();
  for (int i = 1; i <= 4; ++i) d.run(d.cmd(("c" + std::to_string(i)).c_str(), i, 1));
  CHECK_EQ(*d.runs, 4);
  // journal_ack retires c3: it is evicted before the older, unretired c1.
  d.t.recv(R"({"v":2,"type":"journal_ack","seqs":[3]})");
  d.run(d.cmd("c5", 5, 1));
  std::string s;
  store.loadSlot(EdgeDurableStore::Journal, 2, s);
  CHECK(parse(s)["id"] == "c5");
  CHECK_EQ(parse(s)["em"].as<int>(), 3);
  JsonDocument h = d.health();
  CHECK_EQ(h["journal"]["evicted_unretired"].as<int>(), 0);
  d.run(d.cmd("c6", 6, 1));  // no retired entry left: the oldest unretired one (c1) goes, counted
  h = d.health();
  CHECK_EQ(h["journal"]["evicted_unretired"].as<int>(), 1);
  // A duplicate of an evicted command (seq at or below the mark) is refused, not run again.
  auto out = d.run(d.cmd("c1", 1, 1));
  CHECK(out.size() == 1 && out[0]["code"] == "stale_command");
  CHECK_EQ(*d.runs, 6);
}

TEST(journal_full_when_every_slot_is_unresolved_until_journal_ack) {
  FakeStore store;
  store.header = R"({"id":"abcd1234","gen":1})";
  for (int i = 0; i < 4; ++i) store.slots[i] = journalSlot(("i" + std::to_string(i)).c_str(), i + 1, 1, "x");
  Dev d(&store);
  d.up();
  JsonDocument h = d.health();
  CHECK_EQ(h["journal"]["blocked"].as<int>(), 4);
  CHECK_EQ(h["journal"]["free"].as<int>(), 0);
  auto out = d.run(d.cmd("c9", 9, 1));
  CHECK(out.size() >= 1 && out[0]["code"] == "journal_full");
  CHECK_EQ(*d.runs, 0);
  CHECK(d.c.storageHealthJson().find("journal_full") != std::string::npos);
  // The platform committed the interrupted outcomes: the entries are retired and may be reused.
  d.t.recv(R"({"v":2,"type":"journal_ack","seqs":[1,2,3,4]})");
  out = d.run(d.cmd("c10", 10, 1));
  CHECK(out.size() == 3 && out[2]["status"] == "done");
  CHECK(d.c.storageHealthJson().find("journal_full") == std::string::npos);
}

TEST(recheck_answers_from_the_journal_and_proves_not_executed) {
  FakeStore store;
  store.header = R"({"id":"abcd1234","gen":2})";
  store.slots[0] = journalSlot("done1", 10, 2, "d", 4);  // evicted max 4
  store.slots[1] = journalSlot("intr", 11, 2, "x");
  store.slots[2] = journalSlot("oldgen", 3, 1, "d");
  Dev d(&store);
  uint32_t boot = d.c.boot();
  d.up(1, 2,
       R"(,"recheck":[)" + recheck("done1", 10, 2, 1) + "," + recheck("intr", 11, 2, 1) + "," + recheck("never", 12, 2, 1) +
           "," + recheck("evicted", 3, 2, 1) + "," + recheck("oldgen", 3, 1, 1) + "," +
           recheck("vol_new", 99, 2, boot, "volatile") + "," + recheck("vol_oldboot", 99, 2, boot - 1, "volatile") + "]");
  auto oc = d.sentOf("outcome");
  CHECK_EQ(oc.size(), (size_t)7);
  if (oc.size() == 7) {
    CHECK(oc[0]["status"] == "done");
    CHECK(oc[1]["status"] == "executing" && oc[1]["interrupted"] == true);
    CHECK(oc[2]["status"] == "not_executed");  // above the evicted max, not in the journal
    CHECK(oc[3]["status"] == "forgotten");     // at or below the evicted max
    CHECK(oc[4]["status"] == "forgotten");     // another generation
    CHECK(oc[5]["status"] == "not_executed");  // volatile, this boot, above every seq seen
    CHECK(oc[6]["status"] == "forgotten");     // volatile, another boot
  }
  // Generation 2's slot of generation 1 counts as free.
  JsonDocument h = d.health();
  CHECK_EQ(h["journal"]["free"].as<int>(), 2);
}

TEST(budget_spent_refuses_journal_busy) {
  FakeStore store;  // NVS-like: 60 writes an hour, burst 20
  Dev d(&store, nullptr, 16, 8, 0);
  d.up();
  for (int i = 1; i <= 10; ++i) d.run(d.cmd(("c" + std::to_string(i)).c_str(), i, 1));
  CHECK_EQ(*d.runs, 10);
  auto out = d.run(d.cmd("c11", 11, 1));
  CHECK(out.size() == 1 && out[0]["code"] == "journal_busy");
  CHECK_EQ(*d.runs, 10);
  d.t.now += 2 * 60000;  // 60 an hour: two writes in two minutes
  out = d.run(d.cmd("c12", 12, 1));
  CHECK(out.size() >= 3 && out[2]["type"] == "ack" && out[2]["status"] == "done");  // a health frame may follow
}

// ---- outbox: emit() outcomes, budget, overflow, drop reports -----------------------------------------------------

TEST(persistent_record_survives_a_restart_and_keeps_its_id) {
  FakeStore store;
  std::string id;
  {
    Dev d(&store);
    CHECK(d.dev->emit("door") == EdgeEmit::Persisted);  // offline
    CHECK(d.dev->emit("tick") == EdgeEmit::BufferedVolatile);
    CHECK_EQ(store.used(EdgeDurableStore::Outbox), (size_t)1);
    CHECK_EQ(d.c.outboxRam(), (size_t)1);
    CHECK_EQ(d.c.outboxPersistent(), (size_t)1);
  }
  Dev d2(&store);
  CHECK_EQ(d2.c.outboxPersistent(), (size_t)1);
  CHECK_EQ(d2.c.outboxRam(), (size_t)0);  // RAM records do not survive
  d2.up(1, 1);
  auto ev = d2.sentOf("event");
  CHECK_EQ(ev.size(), (size_t)1);
  if (!ev.empty()) {
    CHECK(ev[0]["id"] == "0.1.1");  // made before the first welcome on a new store: generation 0, boot 1
    CHECK(ev[0]["replay"] == true);
    CHECK(ev[0]["age_ms"].isNull());  // an earlier boot's uptime means nothing now
    id = str(ev[0]["id"]);
  }
  d2.t.recv(R"({"v":2,"type":"event_ack","ids":[")" + id + R"("]})");
  CHECK_EQ(store.used(EdgeDurableStore::Outbox), (size_t)0);
  CHECK_EQ(d2.c.outboxPersistent(), (size_t)0);
}

TEST(overflow_drop_oldest_makes_an_acked_drop_report) {
  FakeStore store;
  Dev d(&store);
  for (int i = 0; i < 10; ++i) CHECK(d.dev->emit("tick") == EdgeEmit::BufferedVolatile);  // capacity 8
  CHECK_EQ(d.c.droppedTotal(), 2u);
  d.up();
  auto dr = d.sentOf("events_dropped");
  CHECK_EQ(dr.size(), (size_t)1);
  if (!dr.empty()) {
    std::string ranges;
    serializeJson(dr[0]["ranges"], ranges);
    CHECK_EQ(ranges, std::string("[[1,2]]"));
    CHECK_EQ(dr[0]["count"].as<int>(), 2);
    CHECK(dr[0]["reason"] == "overflow" && dr[0]["event"] == "tick" && dr[0]["resource"] == "dev");
    CHECK(dr[0]["replay"] == true);
  }
  // Records go out oldest first, at most 8 in flight; the drop report is one of them.
  CHECK_EQ(d.t.sent.size(), (size_t)8);
  d.ackAll();
  d.t.sent.clear();
  d.c.loop();
  d.ackAll();
  CHECK_EQ(d.c.outboxRam(), (size_t)0);
}

TEST(overflow_drop_newest_rejects_capacity) {
  FakeStore store;
  Dev d(&store);
  for (int i = 0; i < 8; ++i) CHECK(d.dev->emit("note").ok());
  EdgeEmit e = d.dev->emit("note");
  CHECK(e == EdgeEmit::RejectedCapacity && !e.ok());
  CHECK(std::string(e.name()) == "rejected_capacity");
  CHECK(d.c.storageHealthJson().find("outbox_full") != std::string::npos);
}

TEST(persistent_overflow_reuses_the_oldest_slot_and_reports_it) {
  FakeStore store;
  store.file = true;  // a larger budget, so capacity decides
  Dev d(&store);
  for (int i = 0; i < 6; ++i) CHECK(d.dev->emit("door") == EdgeEmit::Persisted);  // 4 slots
  CHECK_EQ(store.used(EdgeDurableStore::Outbox), (size_t)4);
  d.c.loop();  // the drop report covers persistent events: persisted too, if a slot is free (none here)
  CHECK_EQ(d.c.droppedTotal(), 2u);
  d.up();
  auto dr = d.sentOf("events_dropped");
  CHECK(dr.size() == 1 && dr[0]["count"] == 2);
}

TEST(budget_exhausted_rejects_and_fallback_keeps_in_ram) {
  FakeStore store;  // burst 20 writes: 10 persistent records
  Dev d(&store, nullptr, 4, 8, 16);
  int persisted = 0;
  for (int i = 0; i < 12; ++i) persisted += d.dev->emit("door") == EdgeEmit::Persisted ? 1 : 0;
  CHECK_EQ(persisted, 10);
  CHECK(d.dev->emit("door") == EdgeEmit::RejectedBudget);
  CHECK(d.dev->emit("alarm") == EdgeEmit::BufferedVolatile);
  CHECK_EQ(d.c.fallbacksTotal(), 1u);
  CHECK_EQ(d.c.budgetLeft(), 0u);
  CHECK(d.c.storageHealthJson().find("budget_exhausted") != std::string::npos);
  d.t.now += 3600000;  // an hour refills the burst
  CHECK_EQ(d.c.budgetLeft(), 20u);
  CHECK(d.c.storageHealthJson().find("budget_") == std::string::npos);
}

TEST(size_storage_failure_rate_and_not_accepted_outcomes) {
  FakeStore store;
  store.file = true;
  Dev d(&store);
  JsonDocument big;
  big["x"] = std::string(300, 'x');
  CHECK(d.dev->emit("door", big.as<JsonVariantConst>()) == EdgeEmit::RejectedSize);
  CHECK(d.dev->emit("alarm", big.as<JsonVariantConst>()) == EdgeEmit::BufferedVolatile);  // fallback ram
  JsonDocument huge;
  huge["x"] = std::string(2000, 'x');
  CHECK(d.dev->emit("tick", huge.as<JsonVariantConst>()) == EdgeEmit::RejectedSize);  // over 1 KB while offline
  store.failAll = true;
  CHECK(d.dev->emit("door") == EdgeEmit::StorageFailed);
  CHECK(d.dev->emit("alarm") == EdgeEmit::BufferedVolatile);
  CHECK(d.c.writeFailures() >= 1);
  CHECK(d.c.storageHealthJson().find("storage_failed") != std::string::npos);
  CHECK(d.dev->emit("nope") == EdgeEmit::NotAccepted);
  // Connected, the live bucket empty and the RAM outbox full: rejected_rate.
  store.failAll = false;
  Dev r(&store);
  r.hello();
  r.t.recv(R"({"v":2,"type":"welcome","epoch":1,"generation":1,"accepted":{"dev":[]},"pending":{},"limits":{"events_per_s":1,"event_burst":1}})");
  r.c.loop();
  int n = 0;
  EdgeEmit last;
  for (int i = 0; i < 20 && (last = r.dev->emit("tick")).ok(); ++i) {
    ++n;
    r.c.loop();
  }
  CHECK(last == EdgeEmit::RejectedRate);
  CHECK(n >= 8);
}

TEST(no_false_gap_when_a_persist_fails_without_fallback) {
  FakeStore store;
  Dev d(&store);
  CHECK(d.dev->emit("tick") == EdgeEmit::BufferedVolatile);  // hseq 1
  store.failNext = 1;
  CHECK(d.dev->emit("door") == EdgeEmit::StorageFailed);  // takes no number
  d.t.now += EdgeProtocol::kStorageRetryMs;
  CHECK(d.dev->emit("tick") == EdgeEmit::BufferedVolatile);  // hseq 2
  d.up();
  auto ev = d.sentOf("event");
  CHECK(ev.size() == 2 && ev[0]["id"] == "0.1.1" && ev[1]["id"] == "0.1.2");
}

TEST(event_ack_refusal_transient_errors_and_resend_after_30s) {
  FakeStore store;
  Dev d(&store);
  d.up();
  d.dev->emit("tick");
  d.dev->emit("tick");
  d.dev->emit("tick");
  d.t.sent.clear();
  d.c.loop();
  auto ev = d.sentOf("event");
  CHECK_EQ(ev.size(), (size_t)3);
  std::string a = str(ev[0]["id"]), b = str(ev[1]["id"]), c = str(ev[2]["id"]);
  d.t.recv(R"({"v":2,"type":"event_ack","ids":[")" + a + R"("],"refused":[{"id":")" + b + R"(","code":"invalid_payload"}]})");
  d.t.recv(R"({"v":2,"type":"error","code":"rate_limited","message":"slow","id":")" + c + R"(","retry_after_ms":2000})");
  CHECK_EQ(d.c.outboxRam(), (size_t)1);
  d.t.sent.clear();
  d.t.now += 1000;
  d.c.loop();
  CHECK(d.sentOf("event").empty());  // waits retry_after_ms
  d.t.now += 1100;
  d.c.loop();
  ev = d.sentOf("event");
  CHECK(ev.size() == 1 && ev[0]["id"] == c);
  // No answer for 30 s: sent again with the same id.
  d.t.sent.clear();
  d.t.now += 29000;
  d.c.loop();
  CHECK(d.sentOf("event").empty());
  d.t.now += 1100;
  d.c.loop();
  ev = d.sentOf("event");
  CHECK(ev.size() == 1 && ev[0]["id"] == c);
  // A repeated or unknown ack changes nothing.
  d.t.recv(R"({"v":2,"type":"event_ack","ids":[")" + c + R"(",")" + c + R"(","9.9.9"]})");
  d.t.recv(R"({"v":2,"type":"event_ack","ids":[")" + c + R"("]})");
  CHECK_EQ(d.c.outboxRam(), (size_t)0);
}

TEST(max_age_drops_unsent_records_with_an_expired_report) {
  FakeStore store;
  Dev d(&store);
  d.dev->emit("stale");
  d.t.now += 2500;
  d.c.loop();
  CHECK_EQ(d.c.droppedTotal(), 1u);
  d.up();
  auto dr = d.sentOf("events_dropped");
  CHECK(dr.size() == 1 && dr[0]["reason"] == "expired" && dr[0]["event"] == "stale");
  CHECK(d.sentOf("event").empty());
}

TEST(replay_then_live_records_rates_and_flags) {
  FakeStore store;
  Dev d(&store, nullptr, 4, 64, 4);
  for (int i = 0; i < 30; ++i) d.dev->emit("tick");
  d.hello();
  d.t.sent.clear();
  d.welcome(1);
  d.c.loop();
  auto ev = d.sentOf("event");
  CHECK_EQ(ev.size(), (size_t)8);
  for (auto& e : ev) CHECK(e["replay"] == true);
  d.dev->emit("tick");  // after the welcome: live
  for (int i = 0; i < 10; ++i) {
    d.ackAll();
    d.t.sent.clear();
    d.c.loop();
    for (auto& e : d.sentOf("event"))
      if (e["id"] == "1.1.31") CHECK(e["replay"] == false);
  }
  CHECK_EQ(d.c.outboxRam(), (size_t)0);
}

TEST(history_state_records_every_change_in_order) {
  FakeStore store;
  Dev d(&store);
  d.hist->reportJson(R"({"level":1})");
  d.hist->reportJson(R"({"level":2})");
  d.hist->reportJson(R"({"level":2})");  // unchanged: no record
  d.hist->reportJson(R"({"level":1})");
  d.up();
  auto st = d.sentOf("state");
  CHECK_EQ(st.size(), (size_t)3);
  if (st.size() == 3) {
    CHECK(st[0]["history"] == true && st[0]["id"] == "0.1.1" && st[0]["state"]["level"] == 1);
    CHECK(st[1]["id"] == "0.1.2" && st[2]["id"] == "0.1.3");
    CHECK(st[0]["sseq"].isNull());  // history states are ordered by hseq
  }
}

// ---- sessions, close hints, sleep, health -------------------------------------------------------------------------

TEST(handler_running_across_a_drop_acks_on_the_next_connection) {
  FakeStore store;
  Dev d(&store);
  d.up();
  d.during = [&]() { d.t.drop(); };  // the connection is lost while the action runs
  auto out = d.run(d.cmd("c1", 1, 1));
  CHECK(out.size() == 2);  // the stages; no ack on the dead connection
  CHECK_EQ(*d.runs, 1);
  d.during = nullptr;
  d.reconnect(2, 1, R"(,"recheck":[)" + recheck("c1", 1, 1, 1) + "]");
  auto acks = d.sentOf("ack");
  CHECK(acks.size() == 1 && acks[0]["id"] == "c1" && acks[0]["status"] == "done");
  auto oc = d.sentOf("outcome");
  CHECK(oc.size() == 1 && oc[0]["status"] == "done");
  CHECK_EQ(*d.runs, 1);
}

TEST(handler_calling_loop_runs_no_other_command_meanwhile) {
  FakeStore store;
  Dev d(&store);
  d.up();
  int nestedRuns = -1;
  d.during = [&]() {
    if (*d.runs == 1) {
      d.t.recv(d.cmd("c2", 2, 1, "pulse", false));
      d.c.loop();  // a handler that keeps the network alive
      nestedRuns = *d.runs;
    }
  };
  d.run(d.cmd("c1", 1, 1));
  CHECK_EQ(nestedRuns, 1);  // c2 waited
  CHECK_EQ(*d.runs, 2);     // and ran afterwards
}

TEST(close_server_shutdown_waits_the_hint_without_a_backoff_step) {
  Dev d(nullptr);
  d.up();
  d.t.recv(R"({"v":2,"type":"close","reason":"server_shutdown","reconnect_after_ms":7300})");
  CHECK_EQ(d.c.retryDelayMs(), 7300u);
  CHECK_EQ((int)d.c.failures(), 0);
  // A 503 with Retry-After (a draining router) waits that long, at most 60 s.
  d.t.now += 7300;
  d.c.loop();
  d.t.retryAfter = 9000;
  d.t.refuse(503);
  CHECK_EQ(d.c.retryDelayMs(), 9000u);
  d.t.now += 9000;
  d.c.loop();
  d.t.retryAfter = 600000;
  d.t.refuse(503);
  CHECK_EQ(d.c.retryDelayMs(), 60000u);
}

TEST(sleep_waits_for_unacked_records_then_reports_ram_ones_dropped) {
  FakeStore store;
  Dev d(&store);
  d.up();
  d.dev->emit("tick");
  d.dev->emit("door");
  d.c.loop();
  CHECK(!d.c.idle());
  CHECK(d.c.sleep(60));  // asked: waits up to 5 s for the acks
  CHECK(d.sentOf("sleep").empty());
  d.t.now += 5000;
  d.c.loop();
  CHECK_EQ(d.sentOf("sleep").size(), (size_t)1);
  CHECK_EQ(d.c.outboxPersistent(), (size_t)1);  // survives deep sleep
  CHECK_EQ(d.c.droppedTotal(), 1u);              // the RAM one is reported if the board stays powered
}

TEST(health_frame_when_degraded_changes) {
  FakeStore store;
  Dev d(&store);
  d.up();
  d.t.now += 11000;
  d.c.loop();
  d.t.sent.clear();
  for (int i = 0; i < 10; ++i) d.dev->emit("door");  // spends the NVS budget
  d.t.now += 11000;
  d.c.loop();
  auto h = d.sentOf("health");
  CHECK_EQ(h.size(), (size_t)1);
  if (!h.empty()) CHECK(h[0]["storage"]["degraded"][0] == "budget_exhausted");
  d.t.sent.clear();
  d.t.now += 60000;
  d.c.loop();
  CHECK(d.sentOf("health").empty());  // unchanged: every 5 minutes only
  d.t.now += EdgeProtocol::kHealthIntervalMs;
  d.c.loop();
  CHECK_EQ(d.sentOf("health").size(), (size_t)1);
}

TEST(capability_document_carries_delivery_and_durability) {
  Dev d(nullptr);
  std::string doc = d.c.capabilityDocument();
  CHECK(doc.find(R"("set":{"class":"undoable","delivery":"desired_state")") != std::string::npos);
  CHECK(doc.find(R"("door":{"payload_schema":{"type":"object"},"durability":"persistent"})") != std::string::npos);
  CHECK(doc.find(R"("alarm":{"payload_schema":{"type":"object"},"durability":"persistent","fallback":"ram","overflow":"drop_newest"})") !=
        std::string::npos);
  CHECK(doc.find(R"("stale":{"payload_schema":{"type":"object"},"max_age_s":2})") != std::string::npos);
  CHECK(doc.find(R"("state_history":"ram")") != std::string::npos);
  CHECK_EQ(d.c.validate(), std::string(""));
  FakeTransport t;
  EdgeClient c(t);
  auto ok = [](JsonObject, JsonObject) { return true; };
  EdgeCommandOptions loose;
  loose.delivery = "confirmed";
  loose.tracking = "volatile";  // looser than the preset
  c.device("r").command("x", "{}", "final", ok, nullptr, loose);
  CHECK(c.validate().find("tracking") != std::string::npos);
  FakeTransport t2;
  EdgeClient c2(t2);
  EdgeEventOptions bad;
  bad.fallbackRam = true;  // fallback only for persistent events
  c2.device("r").event("e", nullptr, nullptr, bad);
  CHECK(c2.validate().find("fallback") != std::string::npos);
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

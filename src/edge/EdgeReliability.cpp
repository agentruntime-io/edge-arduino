// AgentRuntime Edge device library - command journal, event outbox, flash write budget and storage health.
// SPDX-License-Identifier: MIT
//
// The reliability parts of protocol v2 (sections 4.3, 5 and 5.7 of the Edge reliability spec), as EdgeClient members.
#include "EdgeConfig.h"
// Full (JSON) build only: compiled when ArduinoJson is on the include path (EdgeConfig.h).
#if EDGE_WITH_JSON
#include <stdio.h>
#include <string.h>

#include <algorithm>

#include "EdgeClient.h"
#include "EdgeJsonValues.h"

using namespace EdgeProtocol;

namespace {

bool validJournalId(const char* s) {
  if (!s || strlen(s) != 8) return false;
  for (const char* p = s; *p; ++p)
    if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'))) return false;
  return true;
}

std::string recordId(uint32_t gen, uint32_t boot, uint32_t hseq) {
  char buf[40];
  snprintf(buf, sizeof buf, "%lu.%lu.%lu", (unsigned long)gen, (unsigned long)boot, (unsigned long)hseq);
  return buf;
}

bool parseRecordId(const char* s, uint32_t& gen, uint32_t& boot, uint32_t& hseq) {
  unsigned long g = 0, b = 0, h = 0;
  char tail = 0;
  if (!s || sscanf(s, "%lu.%lu.%lu%c", &g, &b, &h, &tail) != 3 || h == 0) return false;
  gen = (uint32_t)g;
  boot = (uint32_t)b;
  hseq = (uint32_t)h;
  return true;
}

const char* const kDropReasons[] = {"overflow", "expired", "sleep"};

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// Store, boot counter, generation.

void EdgeClient::setOutboxCapacity(uint16_t ramRecords, uint32_t ramBytes, uint8_t persistentSlots) {
  _ramRecords = ramRecords;
  _ramBytes = ramBytes;
  _ramSet = true;
  _persistSlotsSet = persistentSlots;
}

// Opens the store at begin(): the journal header (journal id and generation), the boot counter, the journal and the
// persistent outbox. Without a persistent store the boot is a random 31-bit number and nothing survives a restart.
void EdgeClient::openStore() {
  _journal.clear();
  _records.clear();
  _storeFailed = false;
  _journalFullSeen = false;
  _droppedTotal = _fallbacksTotal = _writeFailures = _evictedUnretired = _refusedTotal = 0;
  _resolverDone = false;
  _storeOpen = _dstore && _dstore->open();
  bool persistent = _storeOpen && _dstore->persistent();
  bool file = persistent && _dstore->fileStore();
  if (!_ramSet) {
#if defined(ARDUINO_ARCH_RP2040)
    _ramRecords = 32;
    _ramBytes = 8 * 1024;
#elif defined(ARDUINO_ARCH_ESP8266)
    _ramRecords = 16;
    _ramBytes = 4 * 1024;
#else
    _ramRecords = 64;
    _ramBytes = 16 * 1024;
#endif
  }
#if defined(ARDUINO_ARCH_ESP8266)
  const uint8_t fileJournal = kJournalSlotsFileSmall, fileOutbox = kOutboxSlotsFileSmall;
#else
  const uint8_t fileJournal = kJournalSlotsFile, fileOutbox = kOutboxSlotsFile;
#endif
  uint8_t js = _journalSlotsSet ? _journalSlotsSet : (file ? fileJournal : kJournalSlotsNvs);
  _journalSlots = std::max(kJournalMinSlots, std::min(kJournalMaxSlots, js));
  _persistSlots = _persistSlotsSet != 255 ? std::min<uint8_t>(_persistSlotsSet, EdgeDurableStore::kMaxSlots)
                                          : (file ? fileOutbox : kOutboxSlotsNvs);
  _budgetPerHour = file ? kBudgetPerHourFile : kBudgetPerHourNvs;
  _budgetBurst = file ? kBudgetBurstFile : kBudgetBurstNvs;
  _budgetMilli = persistent ? _budgetBurst * 1000 : 0;
  _budgetAt = _t.millis();
  _journalOn = persistent;
  _persistOn = persistent && _persistSlots > 0;
  _generation = 0;
  if (!persistent) {
    if (_dstore && !_storeOpen) {
      _storeFailed = true;
      _storeFailedAt = _t.millis();
      log("the durable store could not be opened: no journal and no persistent outbox this boot");
    }
    _journalId.clear();
    _boot = (_t.random32() & 0x7FFFFFFFu) | 1u;  // section 5.1: no persistence, a random 31-bit boot
    return;
  }
  std::string h;
  JsonDocument hd;
  if (_dstore->loadHeader(h) && !deserializeJson(hd, h) && validJournalId(hd["id"].as<const char*>())) {
    _journalId = hd["id"].as<const char*>();
    _generation = hd["gen"].as<uint32_t>();
  } else {
    // An empty store: a new journal id. The generation is 0 until the first welcome gives one.
    char id[9];
    snprintf(id, sizeof id, "%08lx", (unsigned long)_t.random32());
    _journalId = id;
    _generation = 0;
    if (!saveJournalHeader()) {
      storeFailed();
      _journalOn = _persistOn = false;
    }
  }
  uint32_t b = 0;
  _dstore->loadCounter(EdgeDurableStore::BootCounter, b);
  _boot = b + 1;
  if (_boot == 0) _boot = 1;
  if (!_dstore->saveCounter(EdgeDurableStore::BootCounter, _boot)) {
    ++_writeFailures;
    storeFailed();
  }
  loadJournal();
  loadOutbox();
}

bool EdgeClient::saveJournalHeader() {
  JsonDocument hd;
  hd["id"] = _journalId;
  hd["gen"] = _generation;
  std::string s;
  serializeJson(hd, s);
  if (_dstore->saveHeader(s)) return true;
  ++_writeFailures;
  return false;
}

// The generation from a welcome (section 5.1): stored with the journal header. Journal entries of another generation
// count as evicted from now on. The running boot keeps its number: this session's state is ordered by it.
void EdgeClient::adoptGeneration(uint32_t gen) {
  if (gen == _generation) return;
  log("generation %lu (was %lu)", (unsigned long)gen, (unsigned long)_generation);
  _generation = gen;
  if (_journalOn && !saveJournalHeader()) storeFailed();
}

bool EdgeClient::wipeDurableStore() {
  if (!_dstore) return false;
  bool ok = _dstore->wipe();
  openStore();
  return ok;
}

bool EdgeClient::storeHealthy() { return !_storeFailed || _t.millis() - _storeFailedAt >= kStorageRetryMs; }

void EdgeClient::storeFailed() {
  _storeFailed = true;
  _storeFailedAt = _t.millis();
}

void EdgeClient::storeOk() { _storeFailed = false; }

// ---------------------------------------------------------------------------------------------------------------
// Flash write budget (section 5.2): a token bucket shared by journal reservations and persistent records.

void EdgeClient::refillBudget() {
  if (!_budgetPerHour) return;
  uint32_t now = _t.millis();
  uint32_t elapsed = now - _budgetAt;
  uint64_t add = (uint64_t)elapsed * _budgetPerHour / 3600;  // milli-tokens
  uint32_t cap = _budgetBurst * 1000;
  if (_budgetMilli + add >= cap) {
    _budgetMilli = cap;
    _budgetAt = now;
  } else if (add) {
    _budgetMilli += (uint32_t)add;
    _budgetAt += (uint32_t)(add * 3600 / _budgetPerHour);
  }
}

bool EdgeClient::takeBudget(uint32_t n) {
  refillBudget();
  if (_budgetMilli < n * 1000) return false;
  _budgetMilli -= n * 1000;
  return true;
}

uint32_t EdgeClient::budgetLeft() {
  refillBudget();
  return _budgetMilli / 1000;
}

// ---------------------------------------------------------------------------------------------------------------
// Command journal (section 4.3).

std::string EdgeClient::journalEntryJson(const JEntry& e) const {
  JsonDocument d;
  d["id"] = e.id;
  d["seq"] = e.seq;
  d["gen"] = e.gen;
  char st[2] = {e.st, 0};
  d["st"] = st;
  d["k"] = e.k;
  if (!e.r.empty()) d["r"] = serialized(e.r);
  if (e.rt) d["rt"] = true;
  if (!e.e.empty()) d["e"] = e.e;
  if (e.st == 'v') {
    char vs[2] = {e.vs, 0};
    d["vs"] = vs;
  }
  d["em"] = e.em;
  std::string s;
  serializeJson(d, s);
  return s;
}

bool EdgeClient::writeJournal(uint8_t slot, const JEntry& e) {
  if (!_journalOn) return false;
  std::string s = journalEntryJson(e);
  if (s.size() > EdgeDurableStore::kMaxRecordBytes || !_dstore->saveSlot(EdgeDurableStore::Journal, slot, s)) {
    ++_writeFailures;
    return false;
  }
  return true;
}

void EdgeClient::loadJournal() {
  _journal.assign(_journalSlots, JEntry());
  if (!_journalOn) return;
  for (uint8_t i = 0; i < _journalSlots; ++i) {
    std::string s;
    if (!_dstore->loadSlot(EdgeDurableStore::Journal, i, s)) continue;
    JsonDocument d;
    if (deserializeJson(d, s) || !d["id"].is<const char*>() || !d["st"].is<const char*>()) {
      _dstore->eraseSlot(EdgeDurableStore::Journal, i);
      continue;
    }
    JEntry& e = _journal[i];
    e.used = true;
    e.id = d["id"].as<const char*>();
    e.seq = d["seq"].as<long long>();
    e.gen = d["gen"].as<uint32_t>();
    e.st = d["st"].as<const char*>()[0];
    e.k = d["k"] | "";
    if (!d["r"].isNull()) serializeJson(d["r"], e.r);
    e.rt = d["rt"].as<bool>();
    e.e = d["e"] | "";
    e.vs = d["vs"].is<const char*>() ? d["vs"].as<const char*>()[0] : 0;
    e.em = d["em"].as<long long>();
    if (e.st == 'x') e.st = 'i';  // an intent with no outcome after a restart: interrupted (uncertain)
  }
}

int EdgeClient::journalFind(const char* id) const {
  for (size_t i = 0; i < _journal.size(); ++i) {
    const JEntry& e = _journal[i];
    if (e.used && e.gen == _generation && e.id == id) return (int)i;
  }
  return -1;
}

long long EdgeClient::journalEvictedMax() const {
  long long m = 0;
  for (const JEntry& e : _journal)
    if (e.used && e.gen == _generation && e.em > m) m = e.em;
  return m;
}

long long EdgeClient::journalHwm() const {
  long long m = journalEvictedMax();
  for (const JEntry& e : _journal)
    if (e.used && e.gen == _generation && e.seq > m) m = e.seq;
  return m;
}

// A slot that may be reused (section 4.3): an empty one or one of another generation; else a retired finished
// entry, oldest first; else an unretired finished one (counted). Never an executing entry or an unretired
// interrupted one. -1: journal_full.
int EdgeClient::journalReserve(bool& evictsUnretired) const {
  evictsUnretired = false;
  int best = -1;
  for (size_t i = 0; i < _journal.size(); ++i) {
    const JEntry& e = _journal[i];
    if (!e.used || e.gen != _generation) return (int)i;
  }
  for (int pass = 0; pass < 2 && best < 0; ++pass) {
    for (size_t i = 0; i < _journal.size(); ++i) {
      const JEntry& e = _journal[i];
      bool finished = (e.st == 'd' || e.st == 'f' || e.st == 'v') && !e.unrecorded;
      bool ok = pass == 0 ? (e.retired && (finished || e.st == 'i')) : (!e.retired && finished);
      if (ok && (best < 0 || e.seq < _journal[best].seq)) best = (int)i;
    }
    if (best >= 0 && pass == 1) evictsUnretired = true;
  }
  return best;
}

void EdgeClient::journalRetire(long long seq) {
  for (JEntry& e : _journal)
    if (e.used && e.gen == _generation && e.seq == seq) e.retired = true;
}

// Latest-wins (section 3.7): the highest executed seq of a resource/command, in RAM and from the journal.
long long EdgeClient::latestSeq(const std::string& k) const {
  long long m = 0;
  auto it = _latest.find(k);
  if (it != _latest.end()) m = it->second;
  for (const JEntry& e : _journal)
    if (e.used && e.gen == _generation && e.k == k && e.seq > m) m = e.seq;
  return m;
}

// The resolver (section 4.6): once per interrupted entry after boot. A verdict is journaled as v (one write).
void EdgeClient::runResolver() {
  if (!_onInterrupted || !_journalOn) {
    _resolverDone = true;
    return;
  }
  for (size_t i = 0; i < _journal.size(); ++i) {
    JEntry& e = _journal[i];
    if (!e.used || e.gen != _generation || e.st != 'i' || e.resolverAsked) continue;
    if (!storeHealthy() || !takeBudget(1)) return;  // asked again from a later loop()
    e.resolverAsked = true;
    size_t slash = e.k.find('/');
    std::string res = e.k.substr(0, slash), cmd = slash == std::string::npos ? "" : e.k.substr(slash + 1);
    EdgeInterrupted in{e.id.c_str(), res.c_str(), cmd.c_str(), e.seq};
    EdgeResult values;
    EdgeVerdict v = _onInterrupted(in, values);
    if (v != EdgeVerdict::Unknown && values.failure()) v = EdgeVerdict::Failed;
    if (v == EdgeVerdict::Unknown) {
      _budgetMilli += 1000;  // nothing written
      continue;
    }
    JEntry n = e;
    n.st = 'v';
    n.vs = v == EdgeVerdict::Done ? 'd' : 'f';
    n.r.clear();
    n.rt = false;
    n.e = v == EdgeVerdict::Done ? "" : values.failure() ? values.failure() : "failed";
    if (v == EdgeVerdict::Done && (!values.empty() || values.overflow())) {
      EdgeResource* r = find(res.c_str());
      const EdgeResource::Command* c = r ? r->findCommand(cmd.c_str()) : nullptr;
      JsonDocument doc;
      if (valuesToJson(values, c && c->spec ? &c->spec->result : nullptr, _profile, true, doc) == 0) serializeJson(doc, n.r);
      n.rt = n.r.empty() || n.r.size() > kJournalResultBytes;
      if (n.rt) n.r.clear();
    }
    if (writeJournal((uint8_t)i, n)) {
      e = n;
      storeOk();
      log("interrupted command %s resolved: %s", e.id.c_str(), e.vs == 'd' ? "done" : "failed");
    } else {
      storeFailed();
    }
  }
  _resolverDone = true;
}

// ---------------------------------------------------------------------------------------------------------------
// Event outbox (section 5.2, 5.3).

std::string EdgeClient::recordJson(const Record& rec) const {
  JsonDocument d;
  d["id"] = recordId(rec.gen, rec.boot, rec.hseq);
  d["t"] = (int)rec.kind;
  d["r"] = rec.resource;
  if (!rec.name.empty()) d["n"] = rec.name;
  if (!rec.key.empty()) d["k"] = rec.key;
  if (rec.kind == RecDropped) {
    JsonArray rg = d["rg"].to<JsonArray>();
    for (const Range& x : rec.ranges) {
      JsonArray a = rg.add<JsonArray>();
      a.add(x.first);
      a.add(x.last);
    }
    d["c"] = rec.count;
    d["why"] = rec.reason;
  } else {
    d["p"] = serialized(rec.body);
  }
  std::string s;
  serializeJson(d, s);
  return s;
}

bool EdgeClient::recordFromJson(const std::string& s, Record& rec) const {
  JsonDocument d;
  if (deserializeJson(d, s)) return false;
  if (!parseRecordId(d["id"].as<const char*>(), rec.gen, rec.boot, rec.hseq)) return false;
  int t = d["t"].as<int>();
  if (t < 0 || t > 2 || !d["r"].is<const char*>()) return false;
  rec.kind = (RecKind)t;
  rec.resource = d["r"].as<const char*>();
  rec.name = d["n"] | "";
  rec.key = d["k"] | "";
  if (rec.kind == RecDropped) {
    for (JsonArrayConst a : d["rg"].as<JsonArrayConst>()) rec.ranges.push_back(Range{a[0].as<uint32_t>(), a[1].as<uint32_t>()});
    rec.count = d["c"].as<uint32_t>();
    rec.reason = d["why"].as<uint8_t>();
    rec.persistentEvent = true;
    if (rec.ranges.empty() || rec.reason > 2) return false;
  } else {
    if (d["p"].isNull()) return false;
    serializeJson(d["p"], rec.body);
    rec.persistentEvent = true;
  }
  return true;
}

bool EdgeClient::persistRecord(Record& rec) {
  if (!_persistOn || rec.slot < 0) return false;
  std::string s = recordJson(rec);
  if (s.size() > EdgeDurableStore::kMaxRecordBytes || !_dstore->saveSlot(EdgeDurableStore::Outbox, (uint8_t)rec.slot, s)) {
    ++_writeFailures;
    return false;
  }
  return true;
}

void EdgeClient::loadOutbox() {
  if (!_persistOn) return;
  for (uint8_t i = 0; i < _persistSlots; ++i) {
    std::string s;
    if (!_dstore->loadSlot(EdgeDurableStore::Outbox, i, s)) continue;
    Record rec;
    if (!recordFromJson(s, rec)) {
      _dstore->eraseSlot(EdgeDurableStore::Outbox, i);
      continue;
    }
    rec.slot = (int8_t)i;
    rec.thisBoot = false;  // no age is known for a record from an earlier boot
    rec.welcomeSerial = 0;
    rec.frozen = true;
    _records.push_back(rec);
  }
  // Oldest first by (generation, boot, hseq); generation 0 means "not known yet" and sorts with the newest.
  std::sort(_records.begin(), _records.end(), [](const Record& a, const Record& b) {
    uint32_t ga = a.gen ? a.gen : 0xFFFFFFFFu, gb = b.gen ? b.gen : 0xFFFFFFFFu;
    if (ga != gb) return ga < gb;
    if (a.boot != b.boot) return a.boot < b.boot;
    return a.hseq < b.hseq;
  });
}

int EdgeClient::freeOutboxSlot() const {
  for (uint8_t i = 0; i < _persistSlots; ++i) {
    bool used = false;
    for (const Record& r : _records)
      if (r.slot == (int8_t)i) {
        used = true;
        break;
      }
    if (!used) return i;
  }
  return -1;
}

size_t EdgeClient::ramCount() const {
  size_t n = 0;
  for (const Record& r : _records)
    if (r.slot < 0 && r.kind != RecDropped) ++n;
  return n;
}

size_t EdgeClient::ramBytes() const {
  size_t n = 0;
  for (const Record& r : _records)
    if (r.slot < 0 && r.kind != RecDropped) n += r.bytes();
  return n;
}

size_t EdgeClient::outboxRam() const {
  size_t n = 0;
  for (const Record& r : _records)
    if (r.slot < 0) ++n;
  return n;
}

size_t EdgeClient::outboxPersistent() const {
  size_t n = 0;
  for (const Record& r : _records)
    if (r.slot >= 0) ++n;
  return n;
}

void EdgeClient::removeRecord(size_t i, bool erase) {
  Record& rec = _records[i];
  if (erase && rec.slot >= 0 && !_dstore->eraseSlot(EdgeDurableStore::Outbox, (uint8_t)rec.slot)) ++_writeFailures;
  _records.erase(_records.begin() + i);
}

// A dropped record goes into the pending drop report of its (resource, event, reason, generation), which is an outbox
// record of its own (section 5.2). Only records of this boot are reported: a report's ranges are hseqs of its own
// boot. History states are counted only (a drop report names an event).
void EdgeClient::noteDropped(const Record& rec, uint8_t reason) {
  ++_droppedTotal;
  if (rec.kind != RecEvent || !rec.thisBoot || rec.boot != _boot) return;
  // rec is an element of _records in every caller: a new report's push_back can move it, so read it before.
  const uint32_t hseq = rec.hseq;
  const bool persistentEvent = rec.persistentEvent;
  Record* rep = nullptr;
  for (Record& r : _records)
    if (r.kind == RecDropped && !r.frozen && !r.sent && r.reason == reason && r.gen == rec.gen && r.resource == rec.resource &&
        r.name == rec.name && r.ranges.size() < kMaxDropRanges)
      rep = &r;
  if (!rep) {
    Record n;
    n.kind = RecDropped;
    n.gen = rec.gen;
    n.boot = _boot;
    n.hseq = nextHseq();
    n.resource = rec.resource;
    n.name = rec.name;
    n.reason = reason;
    n.createdMs = _t.millis();
    n.welcomeSerial = _welcomes;
    _records.push_back(n);
    rep = &_records.back();
  }
  if (!rep->ranges.empty() && rep->ranges.back().last + 1 == hseq) {
    rep->ranges.back().last = hseq;
  } else {
    rep->ranges.push_back(Range{hseq, hseq});
  }
  ++rep->count;
  if (persistentEvent) rep->persistentEvent = true;
  rep->dirty = true;
}

// drop_oldest: the oldest unsent record of this boot of the same declaration and kind of storage goes. False when
// there is none (records of earlier boots are never dropped: no report could name them).
bool EdgeClient::dropOldest(const std::string& resource, const std::string& name, bool persistent) {
  for (size_t i = 0; i < _records.size(); ++i) {
    Record& r = _records[i];
    if (r.kind == RecDropped || r.sent || !r.thisBoot || r.resource != resource || r.name != name) continue;
    if ((r.slot >= 0) != persistent) continue;
    noteDropped(r, 0);
    removeRecord(i, false);  // a freed flash slot is overwritten by the new record: no erase write
    return true;
  }
  return false;
}

// emit() and history report(): keep the record in flash or RAM per the declaration, or say why not (section 5.2).
EdgeEmit EdgeClient::addRecord(EdgeResource& r, RecKind kind, const char* name, const EdgeEventOptions& opt,
                               std::string body, const char* key) {
  uint32_t now = _t.millis();
  Record rec;
  rec.kind = kind;
  rec.gen = _generation;
  rec.boot = _boot;
  rec.resource = r._key;
  rec.name = name ? name : "";
  rec.key = key ? key : "";
  rec.body = std::move(body);
  rec.createdMs = now;
  rec.welcomeSerial = _welcomes;
  rec.persistentEvent = opt.durability == EdgeDurability::Persistent;
  if (rec.key.size() > 256) return setError("key_too_large"), EdgeEmit(EdgeEmit::RejectedSize);
  bool fallback = false;
  if (rec.persistentEvent) {
    EdgeEmit::Outcome why = EdgeEmit::Persisted;
    rec.hseq = 0xFFFFFFFFu;  // the largest id, for the size check
    if (!_persistOn) {
      why = EdgeEmit::StorageFailed;  // no persistent store on this board
    } else if (recordJson(rec).size() > kMaxPersistentRecordBytes) {
      why = EdgeEmit::RejectedSize;
    } else if (!storeHealthy()) {
      why = EdgeEmit::StorageFailed;
    } else {
      int slot = freeOutboxSlot();
      if (slot < 0) {
        if (opt.overflow == EdgeOverflow::DropNewest || !dropOldest(rec.resource, rec.name, true)) {
          _outboxFullSeen = true;
          return setError("rejected_capacity"), EdgeEmit(EdgeEmit::RejectedCapacity);
        }
        slot = freeOutboxSlot();
      }
      if (slot < 0) {
        return setError("rejected_capacity"), EdgeEmit(EdgeEmit::RejectedCapacity);
      } else if (!takeBudget(2)) {  // the write now and the delete after the ack
        why = EdgeEmit::RejectedBudget;
      } else {
        rec.hseq = nextHseq();
        rec.slot = (int8_t)slot;
        if (persistRecord(rec)) {
          storeOk();
          _records.push_back(rec);
          return EdgeEmit(EdgeEmit::Persisted);
        }
        storeFailed();
        rec.slot = -1;
        why = EdgeEmit::StorageFailed;
        if (!opt.fallbackRam) --_hseq;  // the number was not used: no false gap
      }
    }
    if (!opt.fallbackRam) return setError(EdgeEmit(why).name()), EdgeEmit(why);
    fallback = true;
  }
  // RAM.
  bool connected = _phase == Phase::Ready;
  size_t sz = rec.bytes();
  bool numbered = rec.hseq != 0 && rec.hseq != 0xFFFFFFFFu;  // a persist attempt took a number: give it back
  auto refuse = [&](EdgeEmit::Outcome o) {
    if (numbered && _hseq == rec.hseq) --_hseq;
    setError(EdgeEmit(o).name());
    return EdgeEmit(o);
  };
  if (sz + 128 > kMaxFrameBytes || sz > _ramBytes || (!connected && sz > kMaxRamRecordBytes))
    return refuse(EdgeEmit::RejectedSize);
  while (ramCount() + 1 > _ramRecords || ramBytes() + sz > _ramBytes) {
    _outboxFullSeen = true;
    if (connected && eventTokens() < 1) return refuse(EdgeEmit::RejectedRate);
    if (opt.overflow == EdgeOverflow::DropNewest || !dropOldest(rec.resource, rec.name, false))
      return refuse(EdgeEmit::RejectedCapacity);
  }
  if (rec.hseq == 0 || rec.hseq == 0xFFFFFFFFu) rec.hseq = nextHseq();
  rec.slot = -1;
  if (fallback) ++_fallbacksTotal;
  _records.push_back(rec);
  return EdgeEmit(EdgeEmit::BufferedVolatile);
}

// Records older than their event's max_age_s are dropped unsent (this boot only: uptime has no meaning across boots).
void EdgeClient::expireRecords() {
  uint32_t now = _t.millis();
  for (size_t i = 0; i < _records.size();) {
    Record& rec = _records[i];
    uint32_t maxAge = 0;
    if (rec.kind == RecEvent && rec.thisBoot && !rec.sent) {
      EdgeResource* r = find(rec.resource.c_str());
      const EdgeResource::Event* e = r ? r->findEvent(rec.name.c_str()) : nullptr;
      if (e) maxAge = e->options.maxAgeS;
    }
    if (maxAge && now - rec.createdMs > maxAge * 1000u) {
      noteDropped(rec, 1);
      removeRecord(i, true);
    } else {
      ++i;
    }
  }
}

// Sends unacked records, oldest first: replays (made before this connection's welcome) at the replay rate, new ones
// at the live rate (history states: 1 a second per resource), at most event_window unacked in flight. A record with
// no answer for 30 s is sent again.
void EdgeClient::pumpOutbox() {
  if (_phase != Phase::Ready || _records.empty()) return;
  uint32_t now = _t.millis();
  size_t inflight = 0;
  for (Record& rec : _records) {
    if (rec.sent && now - rec.sentAt >= kRecordResendMs) rec.sent = false;
    if (rec.sent) ++inflight;
  }
  bool replayBlocked = false, liveBlocked = false;
  for (size_t i = 0; i < _records.size() && inflight < _window; ++i) {
    Record& rec = _records[i];
    if (rec.sent || (rec.retryAt && (int32_t)(now - rec.retryAt) < 0)) continue;
    bool replay = rec.welcomeSerial < _welcomes;
    EdgeResource* r = find(rec.resource.c_str());
    if (replay) {
      if (replayBlocked) continue;
      if (!takeToken(_replayTokens, _replayTokensAt, _replayPerS, _replayBurst)) {
        replayBlocked = true;
        continue;
      }
    } else if (rec.kind == RecState) {
      if (r && r->_historyEverSent && now - r->_historySentAt < kStateIntervalMs) continue;
    } else {
      if (liveBlocked) continue;
      eventTokens();
      if (_tokens < 1000) {
        liveBlocked = true;
        continue;
      }
      _tokens -= 1000;
    }
    if (!sendRecord(rec)) return;
    rec.sent = true;
    rec.sentAt = now;
    rec.retryAt = 0;
    if (rec.kind == RecDropped) rec.frozen = true;
    if (rec.kind == RecState && r) {
      r->_historyEverSent = true;
      r->_historySentAt = now;
    }
    ++inflight;
  }
}

bool EdgeClient::sendRecord(Record& rec) {
  JsonDocument d;
  d["v"] = kProtocolVersion;
  d["type"] = rec.kind == RecEvent ? "event" : rec.kind == RecState ? "state" : "events_dropped";
  d["id"] = recordId(rec.gen, rec.boot, rec.hseq);
  d["resource"] = rec.resource;
  if (rec.kind == RecEvent) {
    d["event"] = rec.name;
    if (!rec.key.empty()) d["key"] = rec.key;
    d["payload"] = serialized(rec.body);
  } else if (rec.kind == RecState) {
    d["history"] = true;
    d["state"] = serialized(rec.body);
  } else {
    d["event"] = rec.name;
    JsonArray rg = d["ranges"].to<JsonArray>();
    for (const Range& x : rec.ranges) {
      JsonArray a = rg.add<JsonArray>();
      a.add(x.first);
      a.add(x.last);
    }
    d["count"] = rec.count;
    d["reason"] = kDropReasons[rec.reason < 3 ? rec.reason : 0];
  }
  if (rec.thisBoot) d["age_ms"] = _t.millis() - rec.createdMs;
  d["replay"] = rec.welcomeSerial < _welcomes;
  std::string s;
  serializeJson(d, s);
  if (s.size() > kMaxFrameBytes) {
    log("record %s is over the frame cap; dropped", d["id"].as<const char*>());
    rec.sent = true;  // removed below by the caller's next ack scan never comes: drop it now
    for (size_t i = 0; i < _records.size(); ++i)
      if (&_records[i] == &rec) {
        removeRecord(i, true);
        break;
      }
    return false;
  }
  return sendRaw(s);
}

static bool sameId(const char* id, uint32_t gen, uint32_t boot, uint32_t hseq) {
  uint32_t g, b, h;
  return parseRecordId(id, g, b, h) && g == gen && b == boot && h == hseq;
}

// event_ack is final (section 2.3): a stored or refused record leaves the outbox.
void EdgeClient::handleEventAck(JsonDocument& d) {
  for (JsonVariantConst v : d["ids"].as<JsonArrayConst>()) {
    const char* id = v.as<const char*>();
    for (size_t i = 0; i < _records.size(); ++i)
      if (sameId(id, _records[i].gen, _records[i].boot, _records[i].hseq)) {
        removeRecord(i, true);
        break;
      }
  }
  for (JsonVariantConst v : d["refused"].as<JsonArrayConst>()) {
    const char* id = v["id"].as<const char*>();
    for (size_t i = 0; i < _records.size(); ++i)
      if (sameId(id, _records[i].gen, _records[i].boot, _records[i].hseq)) {
        log("record %s refused: %s", id, v["code"].as<const char*>() ? v["code"].as<const char*>() : "?");
        ++_refusedTotal;
        removeRecord(i, true);
        break;
      }
  }
  if (ramCount() < _ramRecords) _outboxFullSeen = false;
}

// An error frame naming a record: rate_limited, slow_down, unavailable and not_ready are transient (the record is
// sent again after retry_after_ms, default 1 s); any other code is final.
bool EdgeClient::handleRecordError(const char* id, const char* code, uint32_t retryAfterMs) {
  for (size_t i = 0; i < _records.size(); ++i) {
    Record& rec = _records[i];
    if (!sameId(id, rec.gen, rec.boot, rec.hseq)) continue;
    if (!strcmp(code, "rate_limited") || !strcmp(code, "slow_down") || !strcmp(code, "unavailable") ||
        !strcmp(code, "not_ready")) {
      rec.sent = false;
      rec.retryAt = _t.millis() + (retryAfterMs ? retryAfterMs : 1000);
      if (!rec.retryAt) rec.retryAt = 1;
    } else {
      log("record %s refused: %s", id, code);
      ++_refusedTotal;
      removeRecord(i, true);
    }
    return true;
  }
  return false;
}

// A drop report that covers persistent events is persisted too: when it starts (two writes: now and the delete) and
// again while it grows, at most once a minute (one write).
void EdgeClient::persistDropReports(bool force) {
  if (!_persistOn) return;
  uint32_t now = _t.millis();
  for (Record& rec : _records) {
    if (rec.kind != RecDropped || !rec.persistentEvent || !rec.thisBoot) continue;
    if (rec.slot < 0) {
      if (!storeHealthy()) continue;
      int slot = freeOutboxSlot();
      if (slot < 0 || !takeBudget(2)) continue;
      rec.slot = (int8_t)slot;
      if (persistRecord(rec)) {
        rec.dirty = false;
        rec.persistedAt = now;
        storeOk();
      } else {
        rec.slot = -1;
        storeFailed();
      }
    } else if (rec.dirty && (force || now - rec.persistedAt >= kDropPersistIntervalMs)) {
      if (!storeHealthy() || !takeBudget(1)) continue;
      if (persistRecord(rec)) {
        rec.dirty = false;
        rec.persistedAt = now;
        storeOk();
      } else {
        storeFailed();
      }
    }
  }
}

// ---------------------------------------------------------------------------------------------------------------
// Storage health (section 5.7).

std::string EdgeClient::degradedList() {
  std::string out;
  auto add = [&](const char* n) {
    if (!out.empty()) out += ",";
    out += n;
  };
  if (_journalOn || _persistOn) {
    uint32_t left = budgetLeft();
    if (left < 2) {
      add("budget_exhausted");
    } else if (left * 10 < _budgetBurst) {
      add("budget_low");
    }
  }
  bool unused;
  if (_journalOn && (_journalFullSeen || journalReserve(unused) < 0)) add("journal_full");
  if ((_dstore && !_storeOpen) || !storeHealthy()) add("storage_failed");
  if (_outboxFullSeen || ramCount() >= _ramRecords || (_persistOn && freeOutboxSlot() < 0)) add("outbox_full");
  return out;
}

std::string EdgeClient::storageHealthJson() {
  JsonDocument d;
  bool persistent = _journalOn || _persistOn;
  d["persistent"] = persistent;
  if (_journalOn) {
    JsonObject j = d["journal"].to<JsonObject>();
    uint32_t free = 0, blocked = 0;
    for (const JEntry& e : _journal) {
      if (!e.used || e.gen != _generation) {
        ++free;
      } else if (e.st == 'x' || e.unrecorded || (e.st == 'i' && !e.retired)) {
        ++blocked;
      }
    }
    j["slots"] = _journalSlots;
    j["free"] = free;
    j["blocked"] = blocked;
    j["evicted_unretired"] = _evictedUnretired;
  }
  JsonObject o = d["outbox"].to<JsonObject>();
  JsonArray ram = o["ram"].to<JsonArray>();
  ram.add(ramCount());
  ram.add(_ramRecords);
  JsonArray per = o["persistent"].to<JsonArray>();
  per.add(outboxPersistent());
  per.add(_persistOn ? _persistSlots : 0);
  if (persistent) {
    JsonObject b = d["budget"].to<JsonObject>();
    b["left"] = budgetLeft();
    b["per_hour"] = _budgetPerHour;
  }
  uint32_t now = _t.millis(), oldest = 0;
  for (const Record& r : _records) {
    uint32_t age = r.thisBoot ? now - r.createdMs : now;  // earlier boots: at least this boot's uptime
    if (age > oldest) oldest = age;
  }
  d["oldest_undelivered_s"] = oldest / 1000;
  d["dropped_total"] = _droppedTotal;
  d["fallbacks_total"] = _fallbacksTotal;
  d["write_failures"] = _writeFailures;
  JsonArray deg = d["degraded"].to<JsonArray>();
  std::string list = degradedList();
  size_t at = 0;
  while (at < list.size()) {
    size_t comma = list.find(',', at);
    if (comma == std::string::npos) comma = list.size();
    deg.add(list.substr(at, comma - at));
    at = comma + 1;
  }
  std::string s;
  serializeJson(d, s);
  return s;
}

// A health frame at most every 5 minutes, and soon (at most every 10 s) when the degraded list changes.
void EdgeClient::sendHealth(bool force) {
  if (_phase != Phase::Ready) return;
  uint32_t now = _t.millis();
  if (!_healthEverSent) {
    _healthEverSent = true;
    _healthAt = now;  // hello carried the storage block
    _lastDegraded = degradedList();
    return;
  }
  if (now - _healthAt < 10000) return;
  std::string deg = degradedList();
  if (!force && deg == _lastDegraded && now - _healthAt < kHealthIntervalMs) return;
  JsonDocument h;
  h["v"] = kProtocolVersion;
  h["type"] = "health";
  h["storage"] = serialized(storageHealthJson());
  if (send(h)) {
    _healthAt = now;
    _lastDegraded = deg;
  }
}

#endif  // EDGE_WITH_JSON

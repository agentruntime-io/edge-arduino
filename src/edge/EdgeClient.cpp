// AgentRuntime Edge device library - protocol core.
// SPDX-License-Identifier: MIT
#include "EdgeConfig.h"
// Full (JSON) build only: compiled when ArduinoJson is on the include path (EdgeConfig.h).
#if EDGE_WITH_JSON
#include "EdgeClient.h"
#include "EdgeJsonValues.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "EdgeVersion.h"

namespace EdgeProtocol {

uint32_t backoffDelayMs(uint8_t failures, uint32_t random) {
  uint32_t cap = kBackoffMaxMs;
  if (failures < 5) cap = 2000u << failures;  // 2, 4, 8, 16, 32 s
  if (cap > kBackoffMaxMs) cap = kBackoffMaxMs;
  uint32_t low = cap / 2;
  if (low < kBackoffMinMs) low = kBackoffMinMs;
  return low + random % (cap - low + 1);
}

std::string endpointIdFromKey(const std::string& key) {
  static const char kPrefix[] = "are_";
  if (key.compare(0, 4, kPrefix) != 0) return "";
  size_t last = key.rfind('_');
  if (last == std::string::npos || last <= 4 || last + 1 >= key.size()) return "";
  return key.substr(4, last - 4);
}

bool validName(const char* name) {
  if (!name || !name[0]) return false;
  if (name[0] < 'a' || name[0] > 'z') return false;
  size_t n = 1;
  for (const char* p = name + 1; *p; ++p, ++n) {
    char c = *p;
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
  }
  return n <= 63;
}

}  // namespace EdgeProtocol

using namespace EdgeProtocol;

namespace {

size_t runeCount(const std::string& s) {
  size_t n = 0;
  for (unsigned char c : s)
    if ((c & 0xC0) != 0x80) ++n;
  return n;
}

const char* const kDraft2020 = "https://json-schema.org/draft/2020-12/schema";

// Refuses references outside the schema, an absolute $id and a $schema other than draft 2020-12 (the platform's rules).
bool checkSchemaRefs(JsonVariantConst v, std::string& err, int depth) {
  if (depth > kJsonNestingLimit) {
    err = "nested deeper than 32 levels";
    return false;
  }
  if (v.is<JsonObjectConst>()) {
    for (JsonPairConst kv : v.as<JsonObjectConst>()) {
      const char* k = kv.key().c_str();
      if (!strcmp(k, "$ref") || !strcmp(k, "$dynamicRef") || !strcmp(k, "$recursiveRef")) {
        const char* s = kv.value().as<const char*>();
        if (!s || s[0] != '#') {
          err = std::string(k) + " must start with # (no remote references)";
          return false;
        }
      } else if (!strcmp(k, "$id")) {
        const char* s = kv.value().as<const char*>();
        if (s && strchr(s, ':')) {
          err = "$id may not be an absolute URI";
          return false;
        }
      } else if (!strcmp(k, "$schema") && depth == 0) {
        std::string s = kv.value().as<const char*>() ? kv.value().as<const char*>() : "";
        while (!s.empty() && s.back() == '#') s.pop_back();
        if (s != kDraft2020) {
          err = std::string("$schema must be ") + kDraft2020 + " or left out";
          return false;
        }
      }
      if (!checkSchemaRefs(kv.value(), err, depth + 1)) return false;
    }
  } else if (v.is<JsonArrayConst>()) {
    for (JsonVariantConst e : v.as<JsonArrayConst>())
      if (!checkSchemaRefs(e, err, depth + 1)) return false;
  }
  return true;
}

// Parses and checks one schema string. Returns "" when valid.
std::string checkSchema(const std::string& schema, JsonDocument& out) {
  if (schema.size() > kMaxSchemaBytes) return "schema is over 16 KB";
  DeserializationError e = deserializeJson(out, schema, DeserializationOption::NestingLimit(kJsonNestingLimit));
  if (e) return std::string("schema is not valid JSON: ") + e.c_str();
  if (!out.is<JsonObjectConst>()) return "schema must be a JSON object";
  std::string err;
  if (!checkSchemaRefs(out.as<JsonVariantConst>(), err, 0)) return "schema: " + err;
  return "";
}

bool validClass(const std::string& c) { return c == "read_only" || c == "undoable" || c == "final"; }

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// EdgeResource

EdgeResource::EdgeResource(EdgeClient* client, uint8_t index, const char* key, const char* name)
    : _client(client), _index(index), _key(key ? key : ""), _name(name ? name : "") {}

EdgeResource& EdgeResource::command(const char* name, const char* inputSchema, const char* actionClass,
                                    EdgeHandler handler, const char* description,
                                    const EdgeCommandOptions& options) {
  if (_client->_profile) return _client->_declError = "profile_and_device", *this;
  Command c;
  c.name = name ? name : "";
  c.schema = inputSchema ? inputSchema : "";
  c.cls = actionClass ? actionClass : "final";
  c.description = description ? description : "";
  c.handler = handler;
  c.options = options;
  c.delivery = options.delivery ? options.delivery : "";
  c.tracking = options.tracking ? options.tracking : "";
  c.retry = options.retry ? options.retry : "";
  c.options.delivery = c.options.tracking = c.options.retry = nullptr;  // the copies above are used
  // The required args, read once: a command missing one is refused invalid_args (not run). No other schema rule is
  // checked on the device.
  if (!c.schema.empty()) {
    JsonDocument filter;
    filter["required"] = true;
    JsonDocument sd;
    if (!deserializeJson(sd, c.schema, DeserializationOption::Filter(filter)))
      for (JsonVariantConst k : sd["required"].as<JsonArrayConst>())
        if (k.is<const char*>()) c.required.push_back(k.as<const char*>());
  }
  _commands.push_back(c);
  return *this;
}

EdgeResource& EdgeResource::event(const char* name, const char* payloadSchema, const char* description,
                                  const EdgeEventOptions& options) {
  if (_client->_profile) return _client->_declError = "profile_and_device", *this;
  Event e;
  e.name = name ? name : "";
  e.schema = payloadSchema ? payloadSchema : "{\"type\":\"object\"}";
  e.description = description ? description : "";
  e.options = options;
  _events.push_back(e);
  return *this;
}

EdgeResource& EdgeResource::state(const char* stateSchema) {
  if (_client->_profile) return _client->_declError = "profile_and_device", *this;
  _stateSchema = stateSchema ? stateSchema : "";
  return *this;
}

EdgeResource& EdgeResource::stateHistory(EdgeStateHistory history) {
  _history = history;
  return *this;
}

const EdgeResource::Command* EdgeResource::findCommand(const char* name) const {
  for (const Command& c : _commands)
    if (c.name == name) return &c;
  return nullptr;
}

const EdgeResource::Event* EdgeResource::findEvent(const char* name) const {
  for (const Event& e : _events)
    if (e.name == name) return &e;
  return nullptr;
}

const EdgeResource::Answer* EdgeResource::findAnswer(const char* id) const {
  for (const Answer& a : _answers)
    if (!a.id.empty() && a.id == id) return &a;
  return nullptr;
}

void EdgeResource::storeAnswer(const char* id, long long seq, const std::string& frame) {
  _answers[_answerNext].id = id;
  _answers[_answerNext].seq = seq;
  _answers[_answerNext].frame = frame;
  _answerNext = (_answerNext + 1) % kDedupWindow;
}

EdgeEmit EdgeResource::emit(const char* event, const EdgeFieldsBase& payload, const char* key) {
  const Event* e = event ? findEvent(event) : nullptr;
  if (!e) return _client->setError("unknown_event"), EdgeEmit(EdgeEmit::NotAccepted);
  return emit(*e, payload, key);
}

EdgeEmit EdgeResource::emit(const Event& e, const EdgeFieldsBase& payload, const char* key) {
  EdgeClient& c = *_client;
  if (!c._boot) return c.setError("not_ready"), EdgeEmit(EdgeEmit::NotAccepted);  // before begin()
  // Before the first welcome of this boot nothing is known about acceptance: the record is kept, and the platform
  // refuses it later (event_ack refused) if the resource is not accepted.
  if (c._welcomes > 0 && !c.accepted(_key.c_str())) return c.setError("not_accepted"), EdgeEmit(EdgeEmit::NotAccepted);
  JsonDocument d;
  int rc = valuesToJson(payload, e.spec ? &e.spec->fields : nullptr, c._profile, false, d);
  if (rc == -1) return c.setError("invalid_payload"), EdgeEmit(EdgeEmit::NotAccepted);
  if (rc) return c.setError("rejected_size"), EdgeEmit(EdgeEmit::RejectedSize);
  std::string body;
  serializeJson(d, body);
  return c.addRecord(*this, EdgeClient::RecEvent, e.name.c_str(), e.options, body, key);
}

EdgeResource& EdgeResource::onDesired(EdgeHandler handler) {
  _onDesired = handler;
  return *this;
}

bool EdgeResource::report(const EdgeFieldsBase& state) {
  JsonDocument d;
  if (int rc = valuesToJson(state, stateSpec(), _client->_profile, false, d))
    return _client->setError(rc == -1 ? "invalid_state" : "too_large"), false;
  return reportJson(d.as<JsonVariantConst>());
}

bool EdgeResource::reportJson(JsonVariantConst state) {
  std::string s;
  serializeJson(state, s);
  if (s.size() + _key.size() + 96 > kMaxFrameBytes) return _client->setError("too_large"), false;
  if (_history != EdgeStateHistory::Off) {
    // History: every changed state is a record of its own (section 6.2).
    if (s == _state) return true;
    EdgeEventOptions o;
    o.durability = _history == EdgeStateHistory::Persistent ? EdgeDurability::Persistent : EdgeDurability::Ram;
    o.fallbackRam = true;
    EdgeEmit r = _client->addRecord(*this, EdgeClient::RecState, "", o, s, nullptr);
    if (!r.ok()) return _client->setError(r.name()), false;
    _state = s;
    _stateAt = _client->_t.millis();
    return true;
  }
  _state = s;
  _stateAt = _client->_t.millis();
  _statePending = true;
  _client->flushStates(false);
  return true;
}

// ---------------------------------------------------------------------------------------------------------------
// EdgeClient

EdgeClient::EdgeClient(EdgeTransport& transport) : _t(transport) {}

EdgeClient::~EdgeClient() {
  delete _ext;
  for (EdgeResource* r : _resources) delete r;
}

// The endpoint id inside an endpoint key (are_<endpoint id>_<random>), "" when the key is not shaped like one.
static std::string keyEndpoint(const std::string& key) {
  if (key.rfind("are_", 0) != 0 || key.size() > kMaxKeyBytes) return "";
  size_t last = key.rfind('_');
  if (last == std::string::npos || last <= 4 || last + 1 >= key.size()) return "";
  return key.substr(4, last - 4);
}

// The keys to try, best first: the stored next key (a rotation that was not confirmed yet), the stored current key,
// then the compiled-in key. Stored keys of another endpoint than the compiled-in key are skipped (the sketch was
// flashed for another endpoint).
void EdgeClient::loadKeyCandidates(const std::string& compiled) {
  _candidates.clear();
  _candidate = 0;
  std::string want = keyEndpoint(compiled);
  auto add = [&](const std::string& k) {
    std::string ep = keyEndpoint(k);
    if (ep.empty() || (!want.empty() && ep != want)) return;
    for (auto& c : _candidates)
      if (c == k) return;
    _candidates.push_back(k);
  };
  if (_store) {
    std::string next, cur;
    if (_store->load(EdgeKeyStore::Next, next)) add(next);
    if (_store->load(EdgeKeyStore::Current, cur)) add(cur);
  }
  if (!compiled.empty()) {
    if (keyEndpoint(compiled).empty()) {
      _candidates.push_back(compiled);  // not shaped like an endpoint key: the server decides
    } else {
      add(compiled);
    }
  }
}

// After a 401: try the next candidate key at once. A refused stored next key is erased (the platform discarded it).
bool EdgeClient::nextKeyCandidate() {
  if (_candidate + 1 >= _candidates.size()) return false;
  std::string refused = _candidates[_candidate];
  std::string next;
  if (_store && _store->load(EdgeKeyStore::Next, next) && next == refused) {
    _store->erase(EdgeKeyStore::Next);
    log("the stored next key was refused; using the current key");
  }
  ++_candidate;
  _key = _candidates[_candidate];
  _auth = "Bearer " + _key;
  return true;
}

// After a welcome: the key in use is the one to keep. Store it as current first, then drop the next slot, so a power
// cut between the two writes leaves the new key in both slots (never no key).
void EdgeClient::confirmKeyInUse() {
  if (!_store || _key.empty()) return;
  std::string cur, next;
  bool haveCur = _store->load(EdgeKeyStore::Current, cur);
  bool haveNext = _store->load(EdgeKeyStore::Next, next);
  bool rotated = false;
  if (!haveCur || cur != _key) {
    if (!_store->save(EdgeKeyStore::Current, _key.c_str())) {
      log("the key in use could not be stored as current");
      return;
    }
    rotated = haveCur;
  }
  if (haveNext && next == _key) _store->erase(EdgeKeyStore::Next);
  _candidates.assign(1, _key);
  _candidate = 0;
  if (rotated) {
    log("key rotated");
    status(EdgeStatus::KeyRotated);
  }
}

// A rekey frame: the platform sent a new key on this authenticated connection. Store it in the next slot (committed),
// then ack; the server closes with reason "rekey" and the client reconnects at once with the new key. Not stored:
// no ack, the old key keeps working and the platform sends another key later.
bool EdgeClient::handleRekey(JsonDocument& d) {
  const char* id = d["id"].as<const char*>();
  const char* key = d["key"].as<const char*>();
  if (!_store || !id || !*id || !key) return false;
  std::string k = key;
  std::string ep = keyEndpoint(k);
  if (ep.empty() || ep != keyEndpoint(_key) || k == _key) {
    log("rekey frame with a key that is not a new key of this endpoint; ignored");
    return false;
  }
  if (!_store->save(EdgeKeyStore::Next, key)) {
    log("rekey: the new key could not be stored; keeping the current key");
    return false;
  }
  std::string cur = _key;
  _candidates.clear();
  _candidates.push_back(k);
  _candidates.push_back(cur);
  _candidate = 0;
  JsonDocument a;
  a["v"] = kProtocolVersion;
  a["type"] = "rekey_ack";
  a["id"] = id;
  send(a);
  log("rekey: new key stored; waiting for the server to close");
  return true;
}

bool EdgeClient::begin(const char* key, const char* host, uint16_t port, const char* path) {
  _host = host ? host : "router.agentruntime.io";
  _port = port;
  _path = path ? path : "/v1/edge/connect";
  loadKeyCandidates(key ? key : "");
  _key = _candidates.empty() ? "" : _candidates[0];
  _auth = "Bearer " + _key;
  _rekeyReconnect = false;
  if (_fw.empty()) _fw = "edge-arduino/" EDGE_ARDUINO_VERSION;
  _t.onText(&EdgeClient::textThunk, this);
  _t.onDisconnect(&EdgeClient::disconnectThunk, this);
  uint32_t now = _t.millis();
  _tokens = _eventBurst * 1000;
  _tokensAt = now;
  _replayTokens = _replayBurst * 1000;
  _replayTokensAt = now;
  _failures = 0;
  _epoch = 0;
  _welcomes = 0;
  _sseq = 0;
  _hseq = 0;
  _maxSeqSeen = 0;
  _latest.clear();
  _queue.clear();
  _answers.clear();
  openStore();  // boot counter, generation, journal and persistent outbox
  _phase = Phase::Waiting;  // first attempt at once
  _phaseAt = now;
  _waitMs = 0;
  return !_key.empty();
}

static bool validHardwareId(const char* s) {
  if (!s || !*s) return false;
  size_t n = 0;
  for (; s[n]; ++n) {
    char c = s[n];
    bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ':' || c == '_' || c == '-';
    if (!ok || n >= kMaxHardwareIdBytes) return false;
  }
  return true;
}

bool EdgeClient::beginProvisioned(const char* provisioningKey, const char* hardwareId, EdgeKeyStore& store,
                                  EdgeHttpClient& http, const char* host, uint16_t port, const char* path,
                                  const char* provisionPath) {
  _store = &store;
  _http = &http;
  _provisioningKey = provisioningKey ? provisioningKey : "";
  _hardwareId = hardwareId ? hardwareId : "";
  _provisionPath = provisionPath ? provisionPath : "/v1/edge/provision";
  _enrollmentPending = false;
  // begin() loads the stored keys (next, then current), sets up the transport, the boot id and the first attempt;
  // with no stored key that attempt provisions.
  begin("", host, port, path);
  bool have = !_key.empty();
  _needProvision = !have;
  if (have) return true;
  if (_provisioningKey.rfind("arp_", 0) != 0) {
    _lastError = "invalid_provisioning_key";
    log("no stored key and the provisioning key does not start with arp_");
    _phase = Phase::Invalid;
    status(EdgeStatus::ProvisioningRefused, "invalid_provisioning_key");
    return false;
  }
  if (!validHardwareId(_hardwareId.c_str())) {
    _lastError = "invalid_hardware_id";
    log("hardware id must be 1-64 characters of [A-Za-z0-9:_-]");
    _phase = Phase::Invalid;
    status(EdgeStatus::ProvisioningRefused, "invalid_hardware_id");
    return false;
  }
  return true;
}

bool EdgeClient::forgetStoredKey() {
  if (!_store) return false;
  bool a = _store->erase(EdgeKeyStore::Current);
  bool b = _store->erase(EdgeKeyStore::Next);
  return a && b;
}

// Wait a random time in [cap/2, cap] (at least minMs) before the next provisioning try.
void EdgeClient::waitBeforeProvisioning(uint32_t minMs, uint32_t capMs) {
  uint32_t half = capMs / 2;
  _waitMs = half + (half ? _t.random32() % (half + 1) : 0);
  if (_waitMs < minMs) _waitMs = minMs;
  if (_failures < 250) ++_failures;
  _phase = Phase::Waiting;
  _phaseAt = _t.millis();
  log("provisioning again in %lu ms", (unsigned long)_waitMs);
}

// One provisioning request: POST {hardware_id, fw, lib} with the provisioning key. On success the endpoint key is
// stored first (a board that loses power before the write provisions again and gets a new key for the same endpoint,
// because it never connected), then the client connects with it.
void EdgeClient::provisionAttempt() {
  status(EdgeStatus::Provisioning);
  JsonDocument req;
  req["hardware_id"] = _hardwareId;
  req["fw"] = _fw;
  req["lib"] = "edge-arduino/" EDGE_ARDUINO_VERSION;
  std::string body;
  serializeJson(req, body);
  std::string auth = "Bearer " + _provisioningKey;
  int code = 0;
  std::string resp;
  if (!_http->postJson(_host.c_str(), _port, _provisionPath.c_str(), auth.c_str(), body.c_str(), code, resp)) {
    _lastError = "unavailable";
    log("provisioning: no answer");
    status(EdgeStatus::Unavailable, "provision");
    scheduleRetry();
    return;
  }
  JsonDocument d;
  bool parsed = !deserializeJson(d, resp, DeserializationOption::NestingLimit(kJsonNestingLimit));
  const char* err = parsed ? d["error"].as<const char*>() : nullptr;
  if (code == 200 || code == 201) {
    const char* key = parsed ? d["key"].as<const char*>() : nullptr;
    const char* epStatus = parsed ? d["status"].as<const char*>() : nullptr;
    const char* epId = parsed ? d["endpoint_id"].as<const char*>() : nullptr;
    if (!key || strncmp(key, "are_", 4) != 0) {
      _lastError = "unavailable";
      log("provisioning: answer %d without a key", code);
      status(EdgeStatus::Unavailable, "provision");
      scheduleRetry();
      return;
    }
    if (!_store->save(EdgeKeyStore::Current, key)) {
      // Not stored: do not use it. The next try gets a new key for the same endpoint (it never connected).
      _lastError = "key_store_failed";
      log("provisioning: the key could not be stored");
      status(EdgeStatus::ProvisioningRefused, "key_store_failed");
      scheduleRetry();
      return;
    }
    _key = key;
    _auth = "Bearer " + _key;
    _candidates.assign(1, _key);
    _candidate = 0;
    _needProvision = false;
    _failures = 0;
    _endpointId = epId ? epId : "";
    log("provisioned as %s (%s)", _endpointId.c_str(), epStatus ? epStatus : "active");
    status(EdgeStatus::Provisioned, _endpointId.c_str());
    if (epStatus && !strcmp(epStatus, "pending")) {
      _enrollmentPending = true;
      status(EdgeStatus::EnrollmentPending);
    }
    _phase = Phase::Waiting;  // connect at once
    _phaseAt = _t.millis();
    _waitMs = 0;
    return;
  }
  if (code == 429 || code >= 500) {
    _lastError = code == 429 ? "rate_limited" : "unavailable";
    log("provisioning: HTTP %d", code);
    status(EdgeStatus::Unavailable, _lastError.c_str());
    if (code == 429) {
      waitBeforeProvisioning(kProvisionRateLimitedMs, 2 * kProvisionRateLimitedMs);
    } else {
      scheduleRetry();
    }
    return;
  }
  // 400, 401, 403, 409: definite refusals. Retried slowly: an admin may revoke a duplicate, open the re-provisioning
  // window, raise the key's uses or add the board to the allowlist.
  char fallback[16];
  snprintf(fallback, sizeof fallback, "http_%d", code);
  _lastError = err && *err ? err : fallback;
  log("provisioning refused: HTTP %d %s", code, _lastError.c_str());
  status(EdgeStatus::ProvisioningRefused, _lastError.c_str());
  waitBeforeProvisioning(kProvisionRefusedRetryMs / 2, kProvisionRefusedRetryMs);
}

void EdgeClient::end() {
  _t.close();
  _queue.clear();
  _answers.clear();
  _phase = Phase::Idle;
}

void EdgeClient::setKey(const char* key) {
  std::string k = key ? key : "";
  if (k == _key) return;  // after "revoked", only a different key resumes
  _key = k;
  _auth = "Bearer " + _key;
  _candidates.assign(1, _key);
  _candidate = 0;
  if (_store && !_key.empty()) {
    if (!_store->save(EdgeKeyStore::Current, _key.c_str())) log("the new key could not be stored");
    _store->erase(EdgeKeyStore::Next);  // a rotation in progress is superseded
    _needProvision = false;
  }
  if (_phase == Phase::Idle || _phase == Phase::Invalid) return;
  _t.close();
  _queue.clear();
  _failures = 0;
  _phase = Phase::Waiting;
  _phaseAt = _t.millis();
  _waitMs = 0;
}

EdgeResource& EdgeClient::device(const char* key, const char* name) {
  if (EdgeResource* r = find(key)) return *r;
  if (_profile) _declError = "unknown_resource";
  EdgeResource* r = new EdgeResource(this, (uint8_t)_resources.size(), key, name);
  _resources.push_back(r);
  return *r;
}

EdgeResource* EdgeClient::find(const char* key) {
  if (!key) return nullptr;
  for (EdgeResource* r : _resources)
    if (r->_key == key) return r;
  return nullptr;
}

void EdgeClient::useProfile(const EdgeProfileRef& p) {
  if (!_resources.empty()) {
    _declError = "profile_and_device";
    return;
  }
  for (uint8_t i = 0; i < p.resourceCount; ++i) {
    const EdgeResourceSpec& spec = p.resources[i];
    EdgeResource& r = device(spec.key);
    r._index = spec.index;
    r._spec = &spec;
    for (uint8_t k = 0; k < spec.commandCount; ++k) {
      EdgeResource::Command c;
      c.spec = &spec.commands[k];
      c.name = c.spec->name;
      for (uint8_t f = 0; f < c.spec->args.count; ++f)
        if (c.spec->args.fields[f].flags & kEdgeFieldRequired) c.required.push_back(c.spec->args.fields[f].name);
      r._commands.push_back(c);
    }
    for (uint8_t k = 0; k < spec.eventCount; ++k) {
      EdgeResource::Event e;
      e.spec = &spec.events[k];
      e.name = e.spec->name;
      r._events.push_back(e);
    }
  }
  _profile = &p;
  if (!enableProfileValues(p)) {
    // Not a compile error: the header's tables are not constant expressions, and an old header looks like a new one.
    _declError = "profile_header_outdated: download the profile's Arduino header again";
  }
}

EdgeResource* EdgeClient::byIndex(uint8_t resource) const {
  for (EdgeResource* r : _resources)
    if (r->_index == resource) return r;
  return nullptr;
}

bool EdgeClient::onCommand(uint8_t resource, uint8_t command, EdgeHandler handler) {
  if (EdgeResource* r = _profile ? byIndex(resource) : nullptr)
    for (EdgeResource::Command& c : r->_commands)
      if (c.spec->id == command) return c.handler = handler, true;
  _declError = "unknown_command";
  return false;
}

bool EdgeClient::onDesired(uint8_t resource, EdgeHandler handler) {
  EdgeResource* r = byIndex(resource);
  if (!r) return _declError = "unknown_resource", false;
  r->_onDesired = handler;
  return true;
}

EdgeEmit EdgeClient::emit(uint8_t resource, uint8_t event, const EdgeFieldsBase& payload, const char* key) {
  if (EdgeResource* r = byIndex(resource))
    for (size_t i = 0; i < r->_events.size(); ++i)
      if ((r->_events[i].spec ? r->_events[i].spec->id : i + 1) == event) return r->emit(r->_events[i], payload, key);
  return setError("unknown_event"), EdgeEmit(EdgeEmit::NotAccepted);
}

bool EdgeClient::report(uint8_t resource, const EdgeFieldsBase& state) {
  EdgeResource* r = byIndex(resource);
  return r ? r->report(state) : (setError("unknown_resource"), false);
}

static const char* historyName(EdgeStateHistory h) {
  return h == EdgeStateHistory::Ram ? "ram" : h == EdgeStateHistory::Persistent ? "persistent" : "off";
}

std::string EdgeClient::capabilityDocument() const {
  JsonDocument doc;
  JsonArray rs = doc["resources"].to<JsonArray>();
  for (const EdgeResource* r : _resources) {
    JsonObject o = rs.add<JsonObject>();
    o["key"] = r->_key;
    o["resource_type"] = "device";
    if (!r->_name.empty()) o["name"] = r->_name;
    if (!r->_commands.empty()) {
      JsonObject cs = o["commands"].to<JsonObject>();
      for (const EdgeResource::Command& c : r->_commands) {
        JsonObject co = cs[c.name].to<JsonObject>();
        if (!c.description.empty()) co["description"] = c.description;
        co["class"] = c.cls;
        if (!c.delivery.empty()) co["delivery"] = c.delivery;
        if (c.options.maxQueueS >= 0) co["max_queue_s"] = c.options.maxQueueS;
        if (!c.tracking.empty()) co["tracking"] = c.tracking;
        if (!c.retry.empty()) co["retry"] = c.retry;
        if (c.options.maxTriggerAgeS) co["max_trigger_age_s"] = c.options.maxTriggerAgeS;
        JsonDocument s;
        if (!c.schema.empty() && !deserializeJson(s, c.schema, DeserializationOption::NestingLimit(kJsonNestingLimit)))
          co["input_schema"].set(s.as<JsonVariantConst>());
      }
    }
    if (!r->_events.empty()) {
      JsonObject es = o["events"].to<JsonObject>();
      for (const EdgeResource::Event& e : r->_events) {
        JsonObject eo = es[e.name].to<JsonObject>();
        if (!e.description.empty()) eo["description"] = e.description;
        JsonDocument s;
        if (!deserializeJson(s, e.schema, DeserializationOption::NestingLimit(kJsonNestingLimit)))
          eo["payload_schema"].set(s.as<JsonVariantConst>());
        // Only what differs from the defaults (ram, no fallback, drop_oldest, no age limit).
        if (e.options.durability == EdgeDurability::Persistent) eo["durability"] = "persistent";
        if (e.options.fallbackRam) eo["fallback"] = "ram";
        if (e.options.overflow == EdgeOverflow::DropNewest) eo["overflow"] = "drop_newest";
        if (e.options.maxAgeS) eo["max_age_s"] = e.options.maxAgeS;
      }
    }
    if (!r->_stateSchema.empty()) {
      JsonDocument s;
      if (!deserializeJson(s, r->_stateSchema, DeserializationOption::NestingLimit(kJsonNestingLimit)))
        o["state_schema"].set(s.as<JsonVariantConst>());
    }
    if (r->_history != EdgeStateHistory::Off) o["state_history"] = historyName(r->_history);
  }
  std::string out;
  serializeJson(doc, out);
  return out;
}

// The preset a command gets from its class when it declares none (section 3.3), and its tracking and retry.
static const char* presetOf(const std::string& delivery, const std::string& cls) {
  if (!delivery.empty()) return delivery.c_str();
  if (cls == "read_only") return "online_only";
  if (cls == "undoable") return "queue_until_expiry";
  return "confirmed";
}
static bool validPreset(const std::string& d) {
  return d == "online_only" || d == "queue_until_expiry" || d == "desired_state" || d == "confirmed";
}
static const char* presetTracking(const std::string& p) { return p == "confirmed" ? "journal" : "volatile"; }
static const char* presetRetry(const std::string& p) {
  if (p == "online_only") return "never";
  if (p == "desired_state") return "idempotent";
  return "proven_not_executed";
}

std::string EdgeClient::validate() const {
  if (_declError) return _declError;
  // A profile was checked when it was published; nothing of it goes over the air but its number and hash.
  if (_profile) return "";
  if (_resources.size() > kMaxResources) return "at most 32 resources";
  for (size_t i = 0; i < _resources.size(); ++i) {
    const EdgeResource* r = _resources[i];
    std::string p = "resource " + r->_key + ": ";
    if (!validName(r->_key.c_str())) return p + "key must match ^[a-z][a-z0-9_]{0,62}$";
    if (runeCount(r->_name) > 200) return p + "name is over 200 characters";
    if (r->_commands.size() > kMaxCommands) return p + "at most 32 commands";
    if (r->_events.size() > kMaxEvents) return p + "at most 32 events";
    for (size_t j = 0; j < r->_commands.size(); ++j) {
      const EdgeResource::Command& c = r->_commands[j];
      std::string cp = p + "command " + c.name + ": ";
      if (!validName(c.name.c_str())) return cp + "name must match ^[a-z][a-z0-9_]{0,62}$";
      for (size_t k = 0; k < j; ++k)
        if (r->_commands[k].name == c.name) return cp + "declared twice";
      if (!validClass(c.cls)) return cp + "class must be read_only, undoable or final";
      if (runeCount(c.description) > 1000) return cp + "description is over 1000 characters";
      if (!c.handler) return cp + "no handler";
      if (!c.delivery.empty() && !validPreset(c.delivery))
        return cp + "delivery must be online_only, queue_until_expiry, desired_state or confirmed";
      std::string preset = presetOf(c.delivery, c.cls);
      if (c.options.maxQueueS < -1 || c.options.maxQueueS > 86400) return cp + "max_queue_s must be 0-86400";
      if (preset == "online_only" && c.options.maxQueueS > 0) return cp + "max_queue_s must be 0 with online_only";
      if (!c.tracking.empty() && c.tracking != "journal" && c.tracking != presetTracking(preset))
        return cp + "tracking may only be made stricter (journal)";
      if (!c.retry.empty() && c.retry != "never" && c.retry != presetRetry(preset))
        return cp + "retry may only be made stricter (never)";
      if (c.options.maxTriggerAgeS > 86400) return cp + "max_trigger_age_s must be 1-86400";
      if (!c.schema.empty()) {
        JsonDocument s;
        std::string e = checkSchema(c.schema, s);
        if (!e.empty()) return cp + "input " + e;
      }
    }
    for (size_t j = 0; j < r->_events.size(); ++j) {
      const EdgeResource::Event& ev = r->_events[j];
      std::string ep = p + "event " + ev.name + ": ";
      if (!validName(ev.name.c_str())) return ep + "name must match ^[a-z][a-z0-9_]{0,62}$";
      for (size_t k = 0; k < j; ++k)
        if (r->_events[k].name == ev.name) return ep + "declared twice";
      if (runeCount(ev.description) > 1000) return ep + "description is over 1000 characters";
      if (ev.options.fallbackRam && ev.options.durability != EdgeDurability::Persistent)
        return ep + "fallback ram is only for persistent events";
      if (ev.options.maxAgeS > 604800) return ep + "max_age_s must be 1-604800";
      JsonDocument s;
      std::string e = checkSchema(ev.schema, s);
      if (!e.empty()) return ep + "payload " + e;
    }
    if (!r->_stateSchema.empty()) {
      JsonDocument s;
      std::string e = checkSchema(r->_stateSchema, s);
      if (!e.empty()) return p + "state " + e;
    }
    for (size_t k = 0; k < i; ++k)
      if (_resources[k]->_key == r->_key) return p + "declared twice";
  }
  std::string doc = capabilityDocument();
  if (doc.size() > kMaxDocumentBytes) return "capability document is over 128 KB";
  if (doc.size() + _fw.size() + 1024 > kMaxFrameBytes)
    return "hello frame would be over " + std::to_string(kMaxFrameBytes / 1024) + " KB (EDGE_MAX_FRAME_BYTES)";
  return "";
}

bool EdgeClient::accepted(const char* resourceKey, const char* command) const {
  if (!resourceKey) return false;
  JsonVariantConst v = _accepted[resourceKey];
  if (v.isNull()) return false;
  if (!command) return true;
  for (JsonVariantConst c : v.as<JsonArrayConst>())
    if (c.as<const char*>() && !strcmp(c.as<const char*>(), command)) return true;
  return false;
}

bool EdgeClient::accepted(int resource, int command) const {
  const EdgeResource* r = byIndex((uint8_t)resource);
  if (!r) return false;
  if (!command) return accepted(r->_key.c_str());
  for (size_t i = 0; i < r->_commands.size(); ++i)
    if ((r->_commands[i].spec ? r->_commands[i].spec->id : i + 1) == (size_t)command)
      return accepted(r->_key.c_str(), r->_commands[i].name.c_str());
  return false;
}

bool EdgeClient::pending(const char* resourceKey, const char* command) const {
  if (!resourceKey) return false;
  JsonVariantConst v = _pending[resourceKey];
  if (v.isNull()) return false;
  if (!command) return true;
  for (JsonVariantConst c : v.as<JsonArrayConst>())
    if (c.as<const char*>() && !strcmp(c.as<const char*>(), command)) return true;
  return false;
}

bool EdgeClient::unavailable(const char* resourceKey, const char* command) const {
  if (!resourceKey || !command) return false;
  return !_unavailable[resourceKey][command].isNull();
}

void EdgeClient::loop() {
  if (_ext) _ext->loop();
  if (_phase == Phase::Idle || _phase == Phase::Revoked || _phase == Phase::Invalid) return;
  _t.poll();
  uint32_t now = _t.millis();
  switch (_phase) {
    case Phase::Waiting:
      if (now - _phaseAt >= _waitMs) {
        if (_needProvision) {
          provisionAttempt();
        } else {
          startAttempt();
        }
      }
      break;
    case Phase::Connecting:
      if (_t.connected()) {
        _phase = Phase::Hello;
        _phaseAt = now;
        _lastRx = now;
        _closeReason.clear();
        _closeHint = false;
        JsonDocument hello;
        hello["v"] = kProtocolVersion;
        hello["type"] = "hello";
        hello["fw"] = _fw;
        // Heartbeat (compact protocol spec 5): the client pings; the relay applies the asked value within its limits.
        if (_heartbeatAskS) hello["heartbeat_s"] = _heartbeatAskS;
        hello["max_rx"] = _maxRx;
        // What this client is and supports (Phase 5), and its storage (reliability spec 2.1).
        JsonObject dev = hello["device"].to<JsonObject>();
        if (!_hardwareId.empty()) dev["hardware_id"] = _hardwareId;
        dev["lib"] = "edge-arduino/" EDGE_ARDUINO_VERSION;
        JsonArray feats = dev["features"].to<JsonArray>();
        if (_store) feats.add("rekey");
        if (_journalOn) feats.add("journal");
        if (_persistOn) feats.add("outbox");
        dev["boot"] = _boot;
        dev["generation"] = _generation;
        if (_journalOn) {
          JsonObject j = dev["journal"].to<JsonObject>();
          j["id"] = _journalId;
          j["slots"] = _journalSlots;
        }
        JsonObject ob = dev["outbox"].to<JsonObject>();
        ob["ram"] = _ramRecords;
        ob["persistent"] = _persistOn ? _persistSlots : 0;
        dev["storage"] = serialized(storageHealthJson());
        _healthEverSent = false;  // the hello carries the storage block
        if (_ext) _ext->hello(hello.as<JsonObject>(), dev, feats);
        if (_profile) {
          // A published profile replaces the capability document (compact protocol spec 2.5).
          static const char hex[] = "0123456789abcdef";
          char h[17];
          for (int i = 0; i < 8; ++i) h[2 * i] = hex[_profile->hash[i] >> 4], h[2 * i + 1] = hex[_profile->hash[i] & 15];
          h[16] = 0;
          JsonObject pr = hello["profile"].to<JsonObject>();
          pr["number"] = _profile->number;
          pr["version"] = _profile->version;
          pr["hash"] = h;
        } else {
          hello["capabilities"] = serialized(capabilityDocument());
        }
        status(EdgeStatus::Connected);
        if (!send(hello)) dropConnection();
      } else if (now - _phaseAt >= kConnectTimeoutMs) {
        log("connect timed out");
        dropConnection();
      }
      break;
    case Phase::Hello:
    case Phase::Ready:
      if (!_t.connected()) {
        handleDisconnect(0);
      } else if (!_t.ownsKeepalive() && now - _lastRx >= (_phase == Phase::Ready ? _heartbeatMs + kHeartbeatSlackMs : kIdleTimeoutMs)) {
        log("no frame from the server for %lu ms; reconnecting", (unsigned long)(now - _lastRx));
        dropConnection();
      } else if (_phase == Phase::Ready && !_t.ownsKeepalive() && now - _lastRx >= _heartbeatMs && !_pingSent) {
        // The relay sends no pings: after H without a frame the client pings, and the pong (or any frame) answers.
        JsonDocument ping;
        ping["v"] = kProtocolVersion;
        ping["type"] = "ping";
        _pingSent = send(ping);
      } else if (_phase == Phase::Hello && now - _phaseAt >= kConnectTimeoutMs) {
        log("no welcome; reconnecting");
        dropConnection();
      }
      break;
    default:
      break;
  }
  // Commands run here, not inside the transport's callback, so handlers may emit events and report state. Commands
  // received on a connection that dropped since still run when their epoch is the current one (their answers wait
  // for the next welcome). A handler that calls loop() itself runs no other command meanwhile.
  while (!_running && !_queue.empty() && _phase != Phase::Idle && _phase != Phase::Revoked && _phase != Phase::Invalid) {
    Queued q = _queue.front();
    _queue.pop_front();
    handleCommand(q);
  }
  if (!_resolverDone && !_running) runResolver();
  applyDesired();
  flushStates(false);
  expireRecords();
  pumpOutbox();
  persistDropReports(false);
  sendHealth(false);
  if (_sleepAsk && _phase == Phase::Ready && (idle() || _t.millis() - _sleepAskedAt >= kSleepFlushMs)) {
    uint32_t s = _sleepAsk;
    _sleepAsk = 0;
    finishSleep(s);
  }
}

void EdgeClient::applyDesired() {
  if (_phase != Phase::Ready) return;
  for (EdgeResource* r : _resources) {
    if (!r->_desiredPending) continue;
    r->_desiredPending = false;
    if (!r->_onDesired) {
      log("desired state for %s but no onDesired handler; ignored", r->_key.c_str());
      continue;
    }
    JsonDocument desired;
    if (deserializeJson(desired, r->_desired, DeserializationOption::NestingLimit(kJsonNestingLimit)) ||
        !desired.is<JsonObject>())
      continue;
    if (!valuesFit(desired, r->stateSpec(), _profile)) {
      log("desired state for %s does not match the profile; ignored", r->_key.c_str());
      continue;
    }
    EdgeResult state;
    edgecodec::ByteStore bytes;
    bool ok = r->_onDesired(EdgeArgs(edgecodec::Map(desired, r->stateSpec(), _profile, &bytes)), state) &&
              !state.failure();
    if (!state.empty()) {
      r->report(state);
    } else if (ok) {
      // Apply-then-report: the last reported state with the desired keys set.
      JsonDocument merged;
      if (r->_state.empty() ||
          deserializeJson(merged, r->_state, DeserializationOption::NestingLimit(kJsonNestingLimit)) ||
          !merged.is<JsonObject>())
        merged.to<JsonObject>();
      for (JsonPairConst kv : desired.as<JsonObjectConst>()) merged[kv.key()] = kv.value();
      r->reportJson(merged.as<JsonVariantConst>());
    }
    if (!ok) log("desired state for %s was not applied", r->_key.c_str());
  }
}

void EdgeClient::startAttempt() {
  // The key to try now: after a rekey the new one, after a 401 on a stored key the next candidate.
  if (_candidate < _candidates.size() && _candidates[_candidate] != _key) {
    _key = _candidates[_candidate];
    _auth = "Bearer " + _key;
  }
  std::string err = validate();
  if (!err.empty()) {
    _phase = Phase::Invalid;
    _lastError = err;
    log("capabilities invalid: %s", err.c_str());
    status(EdgeStatus::InvalidCapabilities, err.c_str());
    return;
  }
  _phase = Phase::Connecting;
  _phaseAt = _t.millis();
  status(EdgeStatus::Connecting);
  if (!_t.connect(_host.c_str(), _port, _path.c_str(), _auth.c_str())) {
    log("connect could not start");
    handleDisconnect(0);
  }
}

void EdgeClient::scheduleRetry() {
  _waitMs = backoffDelayMs(_failures, _t.random32());
  if (_failures < 250) ++_failures;
  _phase = Phase::Waiting;
  _phaseAt = _t.millis();
  log("reconnecting in %lu ms", (unsigned long)_waitMs);
}

void EdgeClient::dropConnection() {
  _t.close();
  handleDisconnect(0);
}

void EdgeClient::disconnectThunk(void* ctx, int httpStatus) { static_cast<EdgeClient*>(ctx)->handleDisconnect(httpStatus); }

// A connection change. Admissions run from loop(), never from inside a transport callback, so none is in progress
// here (the admission lock of section 8.5 is the single loop thread); a handler that is running finishes and its ack
// waits for the next welcome.
void EdgeClient::handleDisconnect(int httpStatus) {
  if (_phase != Phase::Connecting && _phase != Phase::Hello && _phase != Phase::Ready) return;
  for (Record& rec : _records) rec.sent = false;  // unacked records go again on the next connection
  uint32_t retryAfter = httpStatus == 503 ? _t.retryAfterMs() : 0;
  if (httpStatus == 403 || (_enrollmentPending && httpStatus == 503)) {
    // Provisioned in admin mode: the router refuses the key (403 enrollment_pending) until an admin approves the
    // board. Also after a restart, when the provisioning answer is no longer known.
    _enrollmentPending = true;
    _lastError = "enrollment_pending";
    status(EdgeStatus::EnrollmentPending, httpStatus == 403 ? "403" : "503");
  } else if (httpStatus == 401 && nextKeyCandidate()) {
    // A stored key the platform no longer takes (a rotation it discarded): the next key, at once.
    _closeReason.clear();
    _phase = Phase::Waiting;
    _phaseAt = _t.millis();
    _waitMs = 0;
    return;
  } else if (httpStatus == 401) {
    _lastError = "unauthorized";
    status(EdgeStatus::Unauthorized, "401");
  } else if (httpStatus == 503) {
    _lastError = "unavailable";
    status(EdgeStatus::Unavailable, "503");
  } else {
    char d[16];
    snprintf(d, sizeof d, "%d", httpStatus);
    status(EdgeStatus::Disconnected, httpStatus ? d : _closeReason.c_str());
  }
  // The router is shutting down (section 7.3): wait the hint it gave, with no backoff step and no added jitter (the
  // hint is already spread).
  if (_closeHint && _closeReason == "server_shutdown") {
    _closeHint = false;
    _closeReason.clear();
    _phase = Phase::Waiting;
    _phaseAt = _t.millis();
    _waitMs = _closeHintMs;
    log("router shutting down: reconnecting in %lu ms", (unsigned long)_waitMs);
    return;
  }
  // The key is dead (rotated) or another connection holds it (replaced): no point retrying soon.
  if (_closeReason == "rotated" || _closeReason == "replaced") {
    if (_failures < 5) _failures = 5;
  }
  // Closed after a rekey we acked: reconnect at once with the new key (Phase 5 part D).
  if (_closeReason == "rekey" && _rekeyReconnect) {
    _rekeyReconnect = false;
    _closeReason.clear();
    _failures = 0;
    _phase = Phase::Waiting;
    _phaseAt = _t.millis();
    _waitMs = 0;
    log("reconnecting at once with the new key");
    return;
  }
  _closeReason.clear();
  _closeHint = false;
  scheduleRetry();
  if (_profileRefused) {
    _profileRefused = false;
    _waitMs = kProfileRefusalMinMs + _t.random32() % (kProfileRefusalMinMs + 1);
    log("profile refused: reconnecting in %lu ms", (unsigned long)_waitMs);
    return;
  }
  if (retryAfter) {
    // A draining router answers 503 with Retry-After: wait that long, at most 60 s.
    _waitMs = retryAfter < kRetryAfterMaxMs ? retryAfter : kRetryAfterMaxMs;
    log("refused with Retry-After: reconnecting in %lu ms", (unsigned long)_waitMs);
  }
}

void EdgeClient::textThunk(void* ctx, const char* data, size_t len) { static_cast<EdgeClient*>(ctx)->handleText(data, len); }

void EdgeClient::handleText(const char* data, size_t len) {
  if (_phase != Phase::Hello && _phase != Phase::Ready) return;
  uint32_t now = _t.millis();
  if (len > kMaxFrameBytes) {
    log("frame over %u bytes ignored", (unsigned)kMaxFrameBytes);
    return;
  }
  JsonDocument d;
  if (deserializeJson(d, data, len, DeserializationOption::NestingLimit(kJsonNestingLimit))) {
    log("frame is not JSON; ignored");
    return;
  }
  if (d["v"].as<int>() != kProtocolVersion) {
    // A router on another protocol version refuses in its own version (for example unsupported_version after a
    // protocol change). Nothing else in such a frame can be trusted, but its error says why the connection ends.
    const char* type = d["type"].as<const char*>();
    if (type && !strcmp(type, "error")) {
      const char* code = d["code"].as<const char*>();
      const char* message = d["message"].as<const char*>();
      log("server error %s (protocol v%d, this library speaks v%d): %s", code ? code : "?", d["v"].as<int>(),
          kProtocolVersion, message ? message : "");
      status(EdgeStatus::ServerError, code ? code : "");
    }
    return;
  }
  _lastRx = now;
  _pingSent = false;
  const char* type = d["type"].as<const char*>();
  if (!type) return;

  if (!strcmp(type, "ping")) {
    JsonDocument pong;
    pong["v"] = kProtocolVersion;
    pong["type"] = "pong";
    if (!d["id"].isNull()) pong["id"] = d["id"];
    send(pong);
  } else if (!strcmp(type, "welcome")) {
    handleWelcome(d);
  } else if (!strcmp(type, "desired")) {
    EdgeResource* r = find(d["resource"].as<const char*>());
    if (!r || !d["state"].is<JsonObjectConst>()) {
      log("desired frame for an unknown resource or without a state object; ignored");
      return;
    }
    r->_desired.clear();
    serializeJson(d["state"], r->_desired);
    r->_desiredPending = true;  // applied from loop(), the latest one wins
  } else if (!strcmp(type, "command")) {
    if (_queue.size() >= kMaxQueuedCommands) {
      const char* id = d["id"].as<const char*>();
      if (id && d["journal"].as<bool>()) {
        sendRefusal(id, "journal_busy", "too many commands waiting");
      } else if (id) {
        JsonDocument a;
        a["v"] = kProtocolVersion;
        a["type"] = "ack";
        a["id"] = id;
        a["status"] = "failed";
        a["error"] = "busy";
        send(a);
      }
      return;
    }
    _queue.push_back(Queued{std::string(data, len), now, _phase == Phase::Hello});
  } else if (!strcmp(type, "recheck")) {
    if (_phase == Phase::Ready && d["items"].is<JsonArrayConst>()) answerRecheck(d["items"].as<JsonArrayConst>());
  } else if (!strcmp(type, "journal_ack")) {
    for (JsonVariantConst s : d["seqs"].as<JsonArrayConst>()) journalRetire(s.as<long long>());
  } else if (!strcmp(type, "event_ack")) {
    handleEventAck(d);
  } else if (!strcmp(type, "rekey")) {
    if (_phase == Phase::Ready && handleRekey(d)) _rekeyReconnect = true;
  } else if (!strcmp(type, "error")) {
    const char* code = d["code"].as<const char*>();
    const char* id = d["id"].as<const char*>();
    // An error naming an outbox record: transient refusals keep the record for a resend (section 2.3).
    if (id && *id && handleRecordError(id, code ? code : "", d["retry_after_ms"].as<uint32_t>())) return;
    log("server error %s: %s", code ? code : "?", d["message"].as<const char*>() ? d["message"].as<const char*>() : "");
    if (_phase == Phase::Hello && code &&
        (!strcmp(code, "unknown_profile") || !strcmp(code, "profile_mismatch") || !strcmp(code, "profile_not_allowed"))) {
      // The platform refused the hello's profile (compact protocol spec 2.6): the firmware or the profile must change,
      // so the next attempt waits 150-300 s; the client does not stop for good.
      _profileRefused = true;
      _lastError = code;
      status(EdgeStatus::ProfileRefused, code);
      return;
    }
    status(EdgeStatus::ServerError, code ? code : "");
  } else if (!strcmp(type, "close")) {
    const char* reason = d["reason"].as<const char*>();
    _closeReason = reason ? reason : "";
    log("server closed the connection: %s", _closeReason.c_str());
    if (_closeReason == "revoked") {
      _t.close();
      _queue.clear();
      _phase = Phase::Revoked;
      _revokedKey = _key;
      _lastError = "revoked";
      status(EdgeStatus::Revoked);
    } else {
      if (_closeReason == "server_shutdown" && d["reconnect_after_ms"].is<uint32_t>()) {
        uint32_t ms = d["reconnect_after_ms"].as<uint32_t>();
        _closeHint = true;
        _closeHintMs = ms > 5 * kBackoffMaxMs ? 5 * kBackoffMaxMs : ms;
      }
      dropConnection();
    }
  } else if (_ext) {
    _ext->frame(type, d);
  }
  // Unknown types are ignored, so newer servers can add frames.
}

// A welcome starts a session (the first one on a connection) or updates the accepted declarations (a pushed one).
// A welcome with another epoch on the same connection is a new session too (a second hello on the same socket).
void EdgeClient::handleWelcome(JsonDocument& d) {
  if (d["endpoint_id"].is<const char*>()) _endpointId = d["endpoint_id"].as<const char*>();
  _accepted.clear();
  _pending.clear();
  _unavailable.clear();
  if (d["accepted"].is<JsonObjectConst>()) _accepted.set(d["accepted"]);
  if (d["pending"].is<JsonObjectConst>()) _pending.set(d["pending"]);
  if (d["unavailable"].is<JsonObjectConst>()) _unavailable.set(d["unavailable"]);
  // The heartbeat the relay applied (compact protocol spec 5); 0 or absent: the default.
  uint32_t hb = d["heartbeat_s"].as<uint32_t>();
  _heartbeatMs = (hb ? hb : kHeartbeatDefaultS) * 1000u;
  JsonVariantConst lim = d["limits"];
  if (lim.is<JsonObjectConst>()) {
    if (lim["events_per_s"].as<uint32_t>()) _eventsPerS = lim["events_per_s"].as<uint32_t>();
    if (lim["event_burst"].as<uint32_t>()) _eventBurst = lim["event_burst"].as<uint32_t>();
    if (lim["replay_per_s"].as<uint32_t>()) _replayPerS = lim["replay_per_s"].as<uint32_t>();
    if (lim["replay_burst"].as<uint32_t>()) _replayBurst = lim["replay_burst"].as<uint32_t>();
    if (lim["event_window"].as<uint32_t>()) _window = lim["event_window"].as<uint32_t>();
  }
  bool first = _phase == Phase::Hello;
  long long epoch = d["epoch"].as<long long>();
  bool newSession = first || (epoch > 0 && epoch != _epoch);
  uint32_t gen = d["generation"].as<uint32_t>();
  if (gen > 0) adoptGeneration(gen);
  if (newSession) {
    _epoch = epoch;  // commands of any other epoch are refused from now on
    ++_welcomes;     // records made before this welcome are replays
    for (Record& rec : _records) rec.sent = false;
  }
  if (first) {
    // Phase 4: how many queued commands the server delivers now (only the first welcome of a connection says).
    _queuedExpected = d["queued"].is<uint32_t>() ? d["queued"].as<uint32_t>() : 0;
    _commandsHandled = 0;
  }
  _phase = Phase::Ready;
  _failures = 0;
  _enrollmentPending = false;  // approved
  if (first) confirmKeyInUse();
  if (first)
    for (EdgeResource* r : _resources)
      if (!r->_state.empty() && r->_history == EdgeStateHistory::Off) r->_statePending = true;
  status(EdgeStatus::Ready, _endpointId.c_str());
  if (_ext) _ext->welcome(first);
  if (newSession) flushAnswers();  // acks and outcomes of commands that finished while no session was up
  for (JsonVariantConst s : d["journal_ack"].as<JsonArrayConst>()) journalRetire(s.as<long long>());
  // Commands whose outcome the platform does not know: one outcome per item, never silence (section 4.5).
  if (d["recheck"].is<JsonArrayConst>()) answerRecheck(d["recheck"].as<JsonArrayConst>());
}

bool EdgeClient::idle() const {
  if (_phase != Phase::Ready) return false;
  if (_sleepAsk && _t.millis() - _sleepAskedAt >= kSleepFlushMs) return true;
  if (!_queue.empty() || _commandsHandled < _queuedExpected || !_answers.empty() || !_records.empty()) return false;
  for (const EdgeResource* r : _resources) {
    if (r->_desiredPending) return false;
    if (r->_statePending && !r->_state.empty() && accepted(r->_key.c_str())) return false;  // a report still to send
  }
  return true;
}

bool EdgeClient::sleep(uint32_t seconds) {
  if (_phase != Phase::Ready || seconds < 1 || seconds > kMaxSleepSeconds) return false;
  flushStates(false);  // a report that is due goes first (one waiting for its 1 s interval stays: check idle())
  if (!idle()) {
    // Unsent records or answers: loop() sends the sleep frame once they are out, or after 5 s.
    _sleepAsk = seconds;
    _sleepAskedAt = _t.millis();
    return true;
  }
  return finishSleep(seconds);
}

bool EdgeClient::finishSleep(uint32_t seconds) {
  JsonDocument s;
  s["v"] = kProtocolVersion;
  s["type"] = "sleep";
  s["for_s"] = seconds;
  if (!send(s)) return false;
  log("going to sleep for %lu s", (unsigned long)seconds);
  // RAM records still unacknowledged do not survive deep sleep: a drop report covers them if the board stays powered.
  for (size_t i = 0; i < _records.size();) {
    Record& rec = _records[i];
    if (rec.slot < 0 && rec.kind != RecDropped) {
      noteDropped(rec, 2);
      removeRecord(i);
    } else {
      ++i;
    }
  }
  _t.close();
  _queue.clear();
  for (Record& rec : _records) rec.sent = false;
  // A board that stays awake comes back after the sleep it announced, without counting it as a failure.
  _phase = Phase::Waiting;
  _phaseAt = _t.millis();
  _waitMs = seconds * 1000u;
  status(EdgeStatus::Asleep);
  return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Commands: the receive path of section 4.4.

bool EdgeClient::testFault(int point, JsonDocument& frame) {
#ifdef EDGE_TEST_HOOKS
  if (_testFault && _testFault(point, frame.as<JsonObjectConst>())) {
    log("test fault: dropping the connection after boundary %d", point);
    dropConnection();
    return true;
  }
#else
  (void)point;
  (void)frame;
#endif
  return false;
}

void EdgeClient::sendRefusal(const char* id, const char* code, const char* message) {
  JsonDocument e;
  e["v"] = kProtocolVersion;
  e["type"] = "error";
  e["code"] = code;
  e["message"] = message;
  e["id"] = id;
  std::string f;
  serializeJson(e, f);
  sendAnswer(f);
}

void EdgeClient::sendAnswer(const std::string& frame) {
  if (_phase == Phase::Ready && _answers.empty() && sendRaw(frame)) return;
  if (_answers.size() >= kMaxPendingAnswers) _answers.pop_front();  // the platform rechecks what it did not learn
  _answers.push_back(frame);
  if (_phase == Phase::Ready) flushAnswers();
}

void EdgeClient::flushAnswers() {
  while (!_answers.empty() && _phase == Phase::Ready) {
    if (!sendRaw(_answers.front())) return;
    _answers.pop_front();
  }
}

static void sendStage(EdgeClient* c, const char* id, const char* stage, bool (EdgeClient::*sendFn)(JsonDocument&));

void EdgeClient::handleCommand(const Queued& q) {
  ++_commandsHandled;
  JsonDocument d;
  if (deserializeJson(d, q.frame, DeserializationOption::NestingLimit(kJsonNestingLimit))) return;
  const char* id = d["id"].as<const char*>();
  if (!id || !id[0]) return;  // cannot answer without an id
  long long seq = d["seq"].as<long long>();
  if (seq > _maxSeqSeen) _maxSeqSeen = seq;
  bool journal = d["journal"].as<bool>();
  if (journal) testFault(3, d);  // boundary 3: the device received the frame

  // 1. The session (section 8.5): the epoch of the current welcome, and never before the connection's welcome.
  _admitting = true;
  struct Unlock {
    bool& f;
    ~Unlock() { f = false; }
  } unlock{_admitting};
  if (q.beforeWelcome || _epoch == 0 || d["epoch"].as<long long>() != _epoch) {
    sendRefusal(id, "stale_session", "the command is for another session");
    return;
  }
  // 2. Admission deadline.
  JsonVariantConst ttl = d["ttl_ms"];
  if (!ttl.isNull() && (double)(uint32_t)(_t.millis() - q.receivedAt) >= ttl.as<double>()) {
    sendRefusal(id, "expired", "the admission deadline passed");
    return;
  }
  const char* rkey = d["resource"].as<const char*>();
  const char* name = d["command"].as<const char*>();
  EdgeResource* r = find(rkey);
  std::string k = std::string(rkey ? rkey : "") + "/" + (name ? name : "");

  // 3. Dedupe: a repeated id is answered from the record without running again.
  if (journal) {
    int s = journalFind(id);
    if (s >= 0) {
      const JEntry& e = _journal[s];
      if (e.st == 'x' && !e.unrecorded) {
        sendStage(this, id, "executing", &EdgeClient::send);
      } else if (e.st == 'i') {
        JsonDocument o;
        o["v"] = kProtocolVersion;
        o["type"] = "outcome";
        o["id"] = id;
        o["seq"] = e.seq;
        o["status"] = "executing";
        o["interrupted"] = true;
        std::string f;
        serializeJson(o, f);
        sendAnswer(f);
      } else {
        JsonDocument a;
        a["v"] = kProtocolVersion;
        a["type"] = "ack";
        a["id"] = id;
        bool done = e.st == 'd' || (e.st == 'v' && e.vs == 'd');
        a["status"] = done ? "done" : "failed";
        if (e.rt) {
          a["result"] = nullptr;
          a["result_truncated"] = true;
        } else if (!e.r.empty()) {
          a["result"] = serialized(e.r);
        }
        if (!e.e.empty()) a["error"] = e.e;
        a["replayed"] = true;
        a["recorded"] = !e.unrecorded;
        std::string f;
        serializeJson(a, f);
        sendAnswer(f);
      }
      return;
    }
    // 4. Replay protection: a seq at or below the journal's high-water mark that the journal does not hold is a stale
    // or evicted duplicate.
    if (seq <= journalHwm()) {
      sendRefusal(id, "stale_command", "the journal has moved past this command");
      return;
    }
  } else if (r) {
    if (const EdgeResource::Answer* a = r->findAnswer(id)) {
      JsonDocument ad;
      if (!deserializeJson(ad, a->frame)) {
        ad["replayed"] = true;
        std::string f;
        serializeJson(ad, f);
        sendAnswer(f);
      }
      return;
    }
  }
  // 5. Latest-wins: never run an older command after a newer one of the same resource and command.
  bool latest = d["order"].is<const char*>() && !strcmp(d["order"].as<const char*>(), "latest");
  if (latest && seq > 0 && seq < latestSeq(k)) {
    sendRefusal(id, "superseded", "a newer command of the same kind already ran");
    return;
  }
  const EdgeResource::Command* c = (r && name) ? r->findCommand(name) : nullptr;
  JsonDocument a;
  a["v"] = kProtocolVersion;
  a["type"] = "ack";
  a["id"] = id;
  if (!r || !c || !c->handler || (!d["args"].isNull() && !d["args"].is<JsonObjectConst>())) {
    a["status"] = "failed";
    a["error"] = !r ? "unknown_resource" : !c || !c->handler ? "unknown_command" : "invalid_args";
    std::string f;
    serializeJson(a, f);
    sendAnswer(f);
    return;
  }
  // 6b. Required args (the input schema's "required" list): refused, not run.
  for (const std::string& req : c->required) {
    if (d["args"].as<JsonObjectConst>()[req.c_str()].isNull()) {
      sendRefusal(id, "invalid_args", ("missing required field " + req).c_str());
      return;
    }
  }
  // The arguments as typed values. With a profile, a value that does not fit its field is refused like a missing one.
  JsonVariantConst args = d["args"];
  if (!valuesFit(args, c->spec ? &c->spec->args : nullptr, _profile)) {
    sendRefusal(id, "invalid_args", "an argument does not fit its field");
    return;
  }
  if (journal) {
    runJournaled(d, c, args, id, seq, k);
    return;
  }
  // 7. A volatile command runs now.
  if (latest && seq > 0 && seq > _latest[k]) _latest[k] = seq;
  _admitting = false;
  JsonDocument result;
  bool truncated = false;
  std::string error;
  if (!runHandler(*c, args, id, result, truncated, error)) {
    a["status"] = "failed";
    a["error"] = error;
  } else {
    a["status"] = "done";
    if (truncated) {
      a["result"] = nullptr;
      a["result_truncated"] = true;
    } else {
      a["result"].set(result.as<JsonVariantConst>());
    }
  }
  std::string frame;
  serializeJson(a, frame);
  if (frame.size() > kMaxFrameBytes) {
    // Too large for a frame: answered without the result, as the journal path does (compact protocol spec 3.5.4).
    a["result"] = nullptr;
    a["result_truncated"] = true;
    frame.clear();
    serializeJson(a, frame);
  }
  r->storeAnswer(id, seq, frame);
  _t.poll();  // a drop while the handler ran: the ack waits for the next welcome
  sendAnswer(frame);
}

bool EdgeClient::runHandler(const EdgeResource::Command& c, JsonVariantConst args, const char* id, JsonDocument& res,
                            bool& truncated, std::string& error) {
  EdgeResult result;
  _runningId = id;
  _running = true;
  edgecodec::ByteStore bytes;
  bool ok = c.handler(EdgeArgs(edgecodec::Map(args, c.spec ? &c.spec->args : nullptr, _profile, &bytes)), result) &&
            !result.failure();
  _running = false;
  _runningId.clear();
  if (ok) {
    int rc = valuesToJson(result, c.spec ? &c.spec->result : nullptr, _profile, true, res);
    truncated = rc == -2;
    if (rc != -1) return true;
    error = "invalid_result";  // a value that does not fit its field
    return false;
  }
  error = result.failure() ? result.failure() : "failed";
  return false;
}

static void sendStage(EdgeClient* c, const char* id, const char* stage, bool (EdgeClient::*sendFn)(JsonDocument&)) {
  JsonDocument s;
  s["v"] = EdgeProtocol::kProtocolVersion;
  s["type"] = "stage";
  s["id"] = id;
  s["stage"] = stage;
  (c->*sendFn)(s);
}

// Steps 6 and 7 for a journal-tracked command: reserve a slot and two writes, commit the intent, run, commit the
// outcome, ack (section 4.2, 4.3).
bool EdgeClient::runJournaled(JsonDocument& d, const EdgeResource::Command* c, JsonVariantConst args, const char* id,
                              long long seq, const std::string& k) {
  if (!_journalOn || !storeHealthy()) {
    sendRefusal(id, "storage_failed", _journalOn ? "the store failed a write; try again later" : "no persistent journal");
    return false;
  }
  bool evictsUnretired = false;
  int slot = journalReserve(evictsUnretired);
  if (slot < 0) {
    _journalFullSeen = true;
    sendRefusal(id, "journal_full", "every journal slot holds an unresolved command");
    sendHealth(true);
    return false;
  }
  if (!takeBudget(2)) {
    sendRefusal(id, "journal_busy", "the flash write budget is spent; try again later");
    return false;
  }
  if (_phase == Phase::Ready) sendStage(this, id, "received", &EdgeClient::send);
  const JEntry& old = _journal[slot];
  JEntry e;
  e.used = true;
  e.id = id;
  e.seq = seq;
  e.gen = _generation;
  e.st = 'x';
  e.k = k;
  if (old.used && old.gen == _generation) e.em = old.em > old.seq ? old.em : old.seq;
  if (!writeJournal((uint8_t)slot, e)) {
    storeFailed();
    sendRefusal(id, "storage_failed", "the journal write failed");
    return false;
  }
  if (evictsUnretired) ++_evictedUnretired;
  _journal[slot] = e;
  _journalFullSeen = false;
  storeOk();
  bool latest = d["order"].is<const char*>() && !strcmp(d["order"].as<const char*>(), "latest");
  if (latest && seq > _latest[k]) _latest[k] = seq;
  _admitting = false;
  testFault(4, d);  // boundary 4: intent committed
  if (_phase == Phase::Ready) sendStage(this, id, "executing", &EdgeClient::send);
  testFault(5, d);  // boundary 5: the action starts
  JsonDocument result;
  bool truncated = false;
  std::string error;
  bool ok = runHandler(*c, args, id, result, truncated, error);
  testFault(6, d);  // boundary 6: the action completed
  JEntry& je = _journal[slot];
  JsonDocument a;
  a["v"] = kProtocolVersion;
  a["type"] = "ack";
  a["id"] = id;
  std::string res;
  if (ok) {
    a["status"] = "done";
    je.st = 'd';
    if (truncated) {
      a["result"] = nullptr;
      a["result_truncated"] = true;
      je.rt = true;
    } else {
      serializeJson(result, res);
      a["result"] = serialized(res);
      if (res.size() > kJournalResultBytes) je.rt = true;
      else je.r = res;
    }
  } else {
    a["status"] = "failed";
    a["error"] = error;
    je.st = 'f';
    je.e = error;
  }
  if (journalEntryJson(je).size() > kJournalEntryBytes && !je.r.empty()) {
    je.r.clear();
    je.rt = true;
  }
  JEntry onFlash = je;
  bool recorded = writeJournal((uint8_t)slot, onFlash);
  if (!recorded) {
    // The flash still says x: after a reboot this command reads interrupted (uncertain), never failed.
    je.unrecorded = true;
    storeFailed();
  } else {
    storeOk();
  }
  a["recorded"] = recorded;
  std::string frame;
  serializeJson(a, frame);
  if (frame.size() > kMaxFrameBytes) {
    a.remove("result");
    a["result"] = nullptr;
    a["result_truncated"] = true;
    frame.clear();
    serializeJson(a, frame);
  }
  testFault(7, d);  // boundary 7: the outcome is committed
  _t.poll();
  sendAnswer(frame);
  return true;
}

void EdgeClient::answerRecheck(JsonArrayConst items) {
  for (JsonVariantConst v : items) {
    if (v.is<JsonObjectConst>()) answerRecheckItem(v.as<JsonObjectConst>());
  }
}

// One recheck item (section 4.5): the device answers what it knows, and proves "never ran" where it can.
void EdgeClient::answerRecheckItem(JsonObjectConst item) {
  const char* id = item["id"].as<const char*>();
  if (!id || !*id) return;
  long long seq = item["seq"].as<long long>();
  uint32_t gen = item["generation"].as<uint32_t>();
  uint32_t boot = item["boot"].as<uint32_t>();
  const char* tracking = item["tracking"].as<const char*>();
  bool journal = tracking && !strcmp(tracking, "journal");
  JsonDocument o;
  o["v"] = kProtocolVersion;
  o["type"] = "outcome";
  o["id"] = id;
  o["seq"] = seq;
  int s = gen == _generation ? journalFind(id) : -1;
  const EdgeResource::Answer* ans = nullptr;
  if (gen == _generation && s < 0)
    for (EdgeResource* r : _resources)
      if ((ans = r->findAnswer(id))) break;
  if (gen != _generation) {
    o["status"] = "forgotten";
  } else if (s >= 0) {
    const JEntry& e = _journal[s];
    if (e.st == 'i') {
      o["status"] = "executing";
      o["interrupted"] = true;
    } else if (e.st == 'x' && !e.unrecorded) {
      o["status"] = "executing";
    } else {
      bool done = e.st == 'd' || (e.st == 'v' && e.vs == 'd');
      o["status"] = done ? "done" : "failed";
      if (e.rt) {
        o["result"] = nullptr;
        o["result_truncated"] = true;
      } else if (!e.r.empty()) {
        o["result"] = serialized(e.r);
      }
      if (!e.e.empty()) o["error"] = e.e;
      if (e.st == 'v') o["resolved"] = true;
      if (e.unrecorded) o["recorded"] = false;
    }
  } else if (ans) {
    JsonDocument a;
    deserializeJson(a, ans->frame);
    o["status"] = a["status"];
    if (!a["result"].isNull()) o["result"] = a["result"];
    if (!a["error"].isNull()) o["error"] = a["error"];
  } else if (_runningId == id) {
    o["status"] = "executing";
  } else if (journal && seq > journalEvictedMax()) {
    o["status"] = "not_executed";
  } else if (!journal && boot == _boot && seq > _maxSeqSeen) {
    o["status"] = "not_executed";
  } else {
    o["status"] = "forgotten";
  }
  std::string f;
  serializeJson(o, f);
  sendAnswer(f);
  ++_rechecksAnswered;
}

bool EdgeClient::send(JsonDocument& doc) {
  std::string s;
  serializeJson(doc, s);
  return sendRaw(s);
}

bool EdgeClient::sendRaw(const std::string& frame) {
  if (frame.size() > kMaxFrameBytes) return false;
  if (_phase != Phase::Hello && _phase != Phase::Ready) return false;
  return _t.sendText(frame.data(), frame.size());
}

// Plain state (resources without state history): the latest state, at most once a second, with sseq for ordering.
void EdgeClient::flushStates(bool force) {
  if (_phase != Phase::Ready) return;
  uint32_t now = _t.millis();
  for (EdgeResource* r : _resources) {
    if (r->_history != EdgeStateHistory::Off) continue;
    if (!r->_statePending || r->_state.empty() || !accepted(r->_key.c_str())) continue;
    if (!force && r->_stateEverSent && now - r->_stateSentAt < kStateIntervalMs) continue;
    JsonDocument d;
    d["v"] = kProtocolVersion;
    d["type"] = "state";
    d["resource"] = r->_key;
    d["state"] = serialized(r->_state);
    d["sseq"] = _sseq + 1;
    d["age_ms"] = now - r->_stateAt;
    if (send(d)) {
      ++_sseq;
      r->_statePending = false;
      r->_stateEverSent = true;
      r->_stateSentAt = now;
    }
  }
}

bool EdgeClient::takeToken(uint32_t& milli, uint32_t& at, uint32_t perS, uint32_t burst) {
  uint32_t now = _t.millis();
  uint32_t elapsed = now - at;
  if (elapsed > 100000) elapsed = 100000;
  at = now;
  milli += elapsed * perS;  // milli-tokens: perS tokens/s = perS milli-tokens/ms
  if (milli > burst * 1000) milli = burst * 1000;
  if (milli < 1000) return false;
  milli -= 1000;
  return true;
}

size_t EdgeClient::eventTokens() {
  uint32_t now = _t.millis();
  uint32_t elapsed = now - _tokensAt;
  if (elapsed > 100000) elapsed = 100000;
  _tokensAt = now;
  _tokens += elapsed * _eventsPerS;
  if (_tokens > _eventBurst * 1000) _tokens = _eventBurst * 1000;
  return _tokens / 1000;
}

void EdgeClient::status(EdgeStatus s, const char* detail) {
  if (_onStatus) _onStatus(s, detail ? detail : "");
}

void EdgeClient::log(const char* fmt, ...) {
  if (!_log) return;
  char buf[192];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  _log(buf);
}

#endif  // EDGE_WITH_JSON

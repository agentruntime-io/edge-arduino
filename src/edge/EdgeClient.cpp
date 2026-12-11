// AgentRuntime Edge device library - protocol core.
// SPDX-License-Identifier: MIT
#include "EdgeClient.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifndef EDGE_ARDUINO_VERSION
#define EDGE_ARDUINO_VERSION "0.1.1"
#endif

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

const char* edgeStatusName(EdgeStatus s) {
  switch (s) {
    case EdgeStatus::Connecting: return "connecting";
    case EdgeStatus::Connected: return "connected";
    case EdgeStatus::Ready: return "ready";
    case EdgeStatus::Disconnected: return "disconnected";
    case EdgeStatus::Unauthorized: return "unauthorized";
    case EdgeStatus::Unavailable: return "unavailable";
    case EdgeStatus::Revoked: return "revoked";
    case EdgeStatus::InvalidCapabilities: return "invalid_capabilities";
    case EdgeStatus::ServerError: return "server_error";
    case EdgeStatus::Provisioning: return "provisioning";
    case EdgeStatus::Provisioned: return "provisioned";
    case EdgeStatus::ProvisioningRefused: return "provisioning_refused";
    case EdgeStatus::EnrollmentPending: return "enrollment_pending";
    case EdgeStatus::KeyRotated: return "key_rotated";
  }
  return "?";
}

// ---------------------------------------------------------------------------------------------------------------
// EdgeResource

EdgeResource::EdgeResource(EdgeClient* client, const char* key, const char* name)
    : _client(client), _key(key ? key : ""), _name(name ? name : "") {}

EdgeResource& EdgeResource::command(const char* name, const char* inputSchema, const char* actionClass,
                                    EdgeCommandHandler handler, const char* description) {
  Command c;
  c.name = name ? name : "";
  c.schema = inputSchema ? inputSchema : "";
  c.cls = actionClass ? actionClass : "final";
  c.description = description ? description : "";
  c.handler = handler;
  _commands.push_back(c);
  return *this;
}

EdgeResource& EdgeResource::event(const char* name, const char* payloadSchema, const char* description) {
  Event e;
  e.name = name ? name : "";
  e.schema = payloadSchema ? payloadSchema : "{\"type\":\"object\"}";
  e.description = description ? description : "";
  _events.push_back(e);
  return *this;
}

EdgeResource& EdgeResource::state(const char* stateSchema) {
  _stateSchema = stateSchema ? stateSchema : "";
  return *this;
}

const EdgeResource::Command* EdgeResource::findCommand(const char* name) const {
  for (const Command& c : _commands)
    if (c.name == name) return &c;
  return nullptr;
}

bool EdgeResource::hasEvent(const char* name) const {
  for (const Event& e : _events)
    if (e.name == name) return true;
  return false;
}

const std::string* EdgeResource::findAnswer(const char* id) const {
  for (const Answer& a : _answers)
    if (!a.id.empty() && a.id == id) return &a.frame;
  return nullptr;
}

void EdgeResource::storeAnswer(const char* id, const std::string& frame) {
  _answers[_answerNext].id = id;
  _answers[_answerNext].frame = frame;
  _answerNext = (_answerNext + 1) % kDedupWindow;
}

bool EdgeResource::emit(const char* event, JsonVariantConst payload, const char* key) {
  EdgeClient& c = *_client;
  if (!c.ready()) return c.setError("not_connected"), false;
  if (!c.accepted(_key.c_str())) return c.setError("not_accepted"), false;
  if (!event || !hasEvent(event)) return c.setError("unknown_event"), false;

  std::string k = (key && key[0]) ? std::string(key) : c.makeEventKey();
  JsonDocument doc;
  doc["v"] = kProtocolVersion;
  doc["type"] = "event";
  doc["resource"] = _key;
  doc["event"] = event;
  doc["key"] = k;
  if (payload.isNull())
    doc["payload"].to<JsonObject>();
  else
    doc["payload"].set(payload);
  if (measureJson(doc) > kMaxFrameBytes) return c.setError("too_large"), false;
  if (!c.takeEventToken()) return c.setError("rate_limited"), false;
  if (!c.send(doc)) return c.setError("send_failed"), false;
  return true;
}

bool EdgeResource::emitJson(const char* event, const char* payloadJson, const char* key) {
  JsonDocument p;
  if (payloadJson && payloadJson[0]) {
    if (deserializeJson(p, payloadJson, DeserializationOption::NestingLimit(kJsonNestingLimit)))
      return _client->setError("invalid_json"), false;
  }
  return emit(event, p.as<JsonVariantConst>(), key);
}

EdgeResource& EdgeResource::onDesired(EdgeDesiredHandler handler) {
  _onDesired = handler;
  return *this;
}

bool EdgeResource::report(JsonVariantConst state) {
  if (!state.is<JsonObjectConst>()) return _client->setError("state_not_object"), false;
  std::string s;
  serializeJson(state, s);
  if (s.size() + _key.size() + 64 > kMaxFrameBytes) return _client->setError("too_large"), false;
  _state = s;
  _statePending = true;
  _client->flushStates(false);
  return true;
}

bool EdgeResource::reportJson(const char* stateJson) {
  JsonDocument d;
  if (!stateJson || deserializeJson(d, stateJson, DeserializationOption::NestingLimit(kJsonNestingLimit)))
    return _client->setError("invalid_json"), false;
  return report(d.as<JsonVariantConst>());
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
  char boot[9];
  snprintf(boot, sizeof boot, "%08lx", (unsigned long)_t.random32());
  _bootId = boot;
  _tokens = kEventBurst * 1000;
  _tokensAt = _t.millis();
  _failures = 0;
  _phase = Phase::Waiting;  // first attempt at once
  _phaseAt = _t.millis();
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
  EdgeResource* r = new EdgeResource(this, key, name);
  _resources.push_back(r);
  return *r;
}

EdgeResource* EdgeClient::find(const char* key) {
  if (!key) return nullptr;
  for (EdgeResource* r : _resources)
    if (r->_key == key) return r;
  return nullptr;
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
      }
    }
    if (!r->_stateSchema.empty()) {
      JsonDocument s;
      if (!deserializeJson(s, r->_stateSchema, DeserializationOption::NestingLimit(kJsonNestingLimit)))
        o["state_schema"].set(s.as<JsonVariantConst>());
    }
  }
  std::string out;
  serializeJson(doc, out);
  return out;
}

std::string EdgeClient::validate() const {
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
  if (doc.size() + _fw.size() + 64 > kMaxFrameBytes)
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

bool EdgeClient::pending(const char* resourceKey, const char* command) const {
  if (!resourceKey) return false;
  JsonVariantConst v = _pending[resourceKey];
  if (v.isNull()) return false;
  if (!command) return true;
  for (JsonVariantConst c : v.as<JsonArrayConst>())
    if (c.as<const char*>() && !strcmp(c.as<const char*>(), command)) return true;
  return false;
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
        JsonDocument hello;
        hello["v"] = kProtocolVersion;
        hello["type"] = "hello";
        hello["fw"] = _fw;
        // Phase 5: what this client is and supports. "rekey" only with a key store to write new keys to.
        JsonObject dev = hello["device"].to<JsonObject>();
        if (!_hardwareId.empty()) dev["hardware_id"] = _hardwareId;
        dev["lib"] = "edge-arduino/" EDGE_ARDUINO_VERSION;
        JsonArray feats = dev["features"].to<JsonArray>();
        if (_store) feats.add("rekey");
        if (_ext) _ext->hello(hello.as<JsonObject>(), dev, feats);
        hello["capabilities"] = serialized(capabilityDocument());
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
      } else if (!_t.ownsKeepalive() && now - _lastRx >= kIdleTimeoutMs) {
        log("no frame from the server for %lu ms; reconnecting", (unsigned long)(now - _lastRx));
        dropConnection();
      } else if (_phase == Phase::Hello && now - _phaseAt >= kConnectTimeoutMs) {
        log("no welcome; reconnecting");
        dropConnection();
      }
      break;
    default:
      break;
  }
  // Commands run here, not inside the transport's callback, so handlers may emit events and report state.
  while (!_queue.empty() && (_phase == Phase::Hello || _phase == Phase::Ready)) {
    Queued q = _queue.front();
    _queue.erase(_queue.begin());
    handleCommand(q);
  }
  applyDesired();
  flushStates(false);
}

void EdgeClient::answerRecheck(JsonArrayConst ids) {
  for (JsonVariantConst v : ids) {
    const char* id = v.as<const char*>();
    if (!id || !id[0]) continue;
    for (EdgeResource* r : _resources) {
      if (const std::string* stored = r->findAnswer(id)) {
        if (sendRaw(*stored)) ++_rechecksAnswered;
        break;
      }
    }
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
    JsonDocument stateDoc;
    JsonObject state = stateDoc.to<JsonObject>();
    bool ok = r->_onDesired(desired.as<JsonObject>(), state);
    if (state.size() > 0) {
      r->report(stateDoc.as<JsonVariantConst>());
    } else if (ok) {
      // Apply-then-report: the last reported state with the desired keys set.
      JsonDocument merged;
      if (r->_state.empty() ||
          deserializeJson(merged, r->_state, DeserializationOption::NestingLimit(kJsonNestingLimit)) ||
          !merged.is<JsonObject>())
        merged.to<JsonObject>();
      for (JsonPairConst kv : desired.as<JsonObjectConst>()) merged[kv.key()] = kv.value();
      r->report(merged.as<JsonVariantConst>());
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
  _queue.clear();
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

void EdgeClient::handleDisconnect(int httpStatus) {
  if (_phase != Phase::Connecting && _phase != Phase::Hello && _phase != Phase::Ready) return;
  _queue.clear();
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
  scheduleRetry();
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
  if (d["v"].as<int>() != kProtocolVersion) return;
  _lastRx = now;
  const char* type = d["type"].as<const char*>();
  if (!type) return;

  if (!strcmp(type, "ping")) {
    JsonDocument pong;
    pong["v"] = kProtocolVersion;
    pong["type"] = "pong";
    if (!d["id"].isNull()) pong["id"] = d["id"];
    send(pong);
  } else if (!strcmp(type, "welcome")) {
    if (d["endpoint_id"].is<const char*>()) _endpointId = d["endpoint_id"].as<const char*>();
    _accepted.clear();
    _pending.clear();
    if (d["accepted"].is<JsonObjectConst>()) _accepted.set(d["accepted"]);
    if (d["pending"].is<JsonObjectConst>()) _pending.set(d["pending"]);
    bool first = _phase == Phase::Hello;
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
        if (!r->_state.empty()) r->_statePending = true;
    status(EdgeStatus::Ready, _endpointId.c_str());
    if (_ext) _ext->welcome(first);
    // Commands whose outcome the cloud did not learn (the connection dropped before the ack arrived): answer each id
    // still in the dedup window with its stored ack. Ids no longer remembered stay unknown in the cloud.
    if (d["recheck"].is<JsonArrayConst>()) answerRecheck(d["recheck"].as<JsonArrayConst>());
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
      if (id) {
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
    _queue.push_back(Queued{std::string(data, len), now});
  } else if (!strcmp(type, "rekey")) {
    if (_phase == Phase::Ready && handleRekey(d)) _rekeyReconnect = true;
  } else if (!strcmp(type, "error")) {
    const char* code = d["code"].as<const char*>();
    log("server error %s: %s", code ? code : "?", d["message"].as<const char*>() ? d["message"].as<const char*>() : "");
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
      dropConnection();
    }
  } else if (_ext) {
    _ext->frame(type, d);
  }
  // Unknown types are ignored, so newer servers can add frames.
}

bool EdgeClient::idle() const {
  if (_phase != Phase::Ready || !_queue.empty() || _commandsHandled < _queuedExpected) return false;
  for (const EdgeResource* r : _resources) {
    if (r->_desiredPending) return false;
    if (r->_statePending && !r->_state.empty() && accepted(r->_key.c_str())) return false;  // a report still to send
  }
  return true;
}

bool EdgeClient::sleep(uint32_t seconds) {
  if (_phase != Phase::Ready || seconds < 1 || seconds > kMaxSleepSeconds) return false;
  flushStates(false);  // a report that is due goes first (one waiting for its 1 s interval stays: check idle())
  JsonDocument s;
  s["v"] = kProtocolVersion;
  s["type"] = "sleep";
  s["for_s"] = seconds;
  if (!send(s)) return false;
  log("going to sleep for %lu s", (unsigned long)seconds);
  _t.close();
  _queue.clear();
  // A board that stays awake comes back after the sleep it announced, without counting it as a failure.
  _phase = Phase::Waiting;
  _phaseAt = _t.millis();
  _waitMs = seconds * 1000u;
  status(EdgeStatus::Disconnected, "sleep");
  return true;
}

void EdgeClient::handleCommand(const Queued& q) {
  ++_commandsHandled;
  JsonDocument d;
  if (deserializeJson(d, q.frame, DeserializationOption::NestingLimit(kJsonNestingLimit))) return;
  const char* id = d["id"].as<const char*>();
  if (!id || !id[0]) return;  // cannot answer without an id

  JsonDocument a;
  a["v"] = kProtocolVersion;
  a["type"] = "ack";
  a["id"] = id;

  EdgeResource* r = find(d["resource"].as<const char*>());
  if (!r) {
    a["status"] = "failed";
    a["error"] = "unknown_resource";
    send(a);
    return;
  }
  if (const std::string* stored = r->findAnswer(id)) {
    sendRaw(*stored);  // a repeated id gets the first answer; the command does not run again
    return;
  }

  JsonVariantConst ttl = d["ttl_ms"];
  bool expired = false;
  if (!ttl.isNull()) {
    double t = ttl.as<double>();
    expired = (double)(uint32_t)(_t.millis() - q.receivedAt) >= t;
  }
  const char* name = d["command"].as<const char*>();
  const EdgeResource::Command* c = name ? r->findCommand(name) : nullptr;
  if (expired) {
    a["status"] = "failed";
    a["error"] = "expired";
  } else if (!c) {
    a["status"] = "failed";
    a["error"] = "unknown_command";
  } else if (!d["args"].isNull() && !d["args"].is<JsonObjectConst>()) {
    a["status"] = "failed";
    a["error"] = "invalid_args";
  } else {
    JsonDocument argsDoc;
    if (d["args"].isNull())
      argsDoc.to<JsonObject>();
    else
      argsDoc.set(d["args"]);
    JsonDocument resDoc;
    JsonObject result = resDoc.to<JsonObject>();
    bool ok = c->handler(argsDoc.as<JsonObject>(), result);
    if (ok) {
      a["status"] = "done";
      a["result"].set(resDoc.as<JsonVariantConst>());
    } else {
      a["status"] = "failed";
      const char* e = result["error"].as<const char*>();
      a["error"] = e ? e : "failed";
    }
  }
  std::string frame;
  serializeJson(a, frame);
  if (frame.size() > kMaxFrameBytes) {
    a.remove("result");
    a["status"] = "failed";
    a["error"] = "result_too_large";
    frame.clear();
    serializeJson(a, frame);
  }
  r->storeAnswer(id, frame);
  sendRaw(frame);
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

void EdgeClient::flushStates(bool force) {
  if (_phase != Phase::Ready) return;
  uint32_t now = _t.millis();
  for (EdgeResource* r : _resources) {
    if (!r->_statePending || r->_state.empty() || !accepted(r->_key.c_str())) continue;
    if (!force && r->_stateEverSent && now - r->_stateSentAt < kStateIntervalMs) continue;
    JsonDocument d;
    d["v"] = kProtocolVersion;
    d["type"] = "state";
    d["resource"] = r->_key;
    d["state"] = serialized(r->_state);
    if (send(d)) {
      r->_statePending = false;
      r->_stateEverSent = true;
      r->_stateSentAt = now;
    }
  }
}

bool EdgeClient::takeEventToken() {
  eventTokens();
  if (_tokens < 1000) return false;
  _tokens -= 1000;
  return true;
}

size_t EdgeClient::eventTokens() {
  uint32_t now = _t.millis();
  uint32_t elapsed = now - _tokensAt;
  if (elapsed > 10000) elapsed = 10000;
  _tokensAt = now;
  _tokens += elapsed * kEventRatePerSecond;  // milli-tokens: 10 tokens/s = 10 milli-tokens/ms
  if (_tokens > kEventBurst * 1000) _tokens = kEventBurst * 1000;
  return _tokens / 1000;
}

std::string EdgeClient::makeEventKey() {
  char buf[32];
  snprintf(buf, sizeof buf, "%s-%lu", _bootId.c_str(), (unsigned long)++_eventCounter);
  return buf;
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

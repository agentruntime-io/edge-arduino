// AgentRuntime Edge Lite - the protocol core over the compact codec (monorepo docs/architecture/
// EDGE_COMPACT_PROTOCOL_SPEC.md). Header-only, fixed-size tables, no heap after begin().
// SPDX-License-Identifier: MIT
//
// Guarantee level: basic (spec 6.5 S4) plus desired state. Connect, hello/welcome, the device-driven heartbeat,
// sleep, close and error handling, commands with the RAM answer window (dedupe and recheck answers), plain state,
// desired state, and live events through a RAM outbox acknowledged by event_ack, with drop reports. Not in Lite: the
// persistent journal and outbox, state history, health frames, OTA, MQTT, provisioning and key rotation (use the
// full build, AgentRuntimeEdge.h). A journal-tracked command is refused journal_required (not executed); the platform
// marks such commands unavailable on a device without a journal (reliability spec 3.3).
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../EdgeTransport.h"
#include "../EdgeVersion.h"
#include "EdgeFields.h"
#include "EdgeLiteConfig.h"
#include "EdgeProfile.h"

// Settings are part of the type's name, so two translation units built with different sizes fail to link instead of
// misbehaving (spec 6.5 S6).
#define EDGE_LITE_NAME2(r, c, e, t, o, b, a, i, s, v) lite_r##r##_c##c##_e##e##_t##t##_o##o##_b##b##_a##a##_i##i##_s##s##_v##v
#define EDGE_LITE_NAME(r, c, e, t, o, b, a, i, s, v) EDGE_LITE_NAME2(r, c, e, t, o, b, a, i, s, v)
#define EDGE_LITE_NS                                                                                                  \
  EDGE_LITE_NAME(EDGE_LITE_MAX_RESOURCES, EDGE_LITE_MAX_COMMANDS, EDGE_LITE_MAX_EVENTS, EDGE_LITE_TX,                  \
                 EDGE_LITE_OUTBOX_RECORDS, EDGE_LITE_RECORD_BYTES, EDGE_LITE_ANSWERS, EDGE_LITE_RESULT_INLINE,         \
                 EDGE_LITE_STATE_BYTES, EDGE_LITE_RESULT_BYTES)

// Status of the connection (onStatus).
enum class EdgeLiteStatus : uint8_t {
  Connecting,
  Connected,  // socket open, hello sent
  Ready,      // welcome received
  Disconnected,
  Unauthorized,         // 401
  Unavailable,          // 503 or an "unavailable" refusal
  Revoked,              // close "revoked": stopped until setKey()
  InvalidCapabilities,  // the platform refused the hello's declarations: stopped (code in detail)
  ProfileRefused,       // unknown_profile, profile_mismatch or profile_not_allowed: retried slowly
  Asleep,
};

// The outcome of emit() (reliability spec 5.2, RAM outbox only in Lite).
enum class EdgeLiteEmit : uint8_t {
  BufferedVolatile,  // kept in RAM until the platform acknowledges it
  RejectedCapacity,  // outbox full (the oldest record of the event is dropped first when possible)
  RejectedSize,      // larger than EDGE_LITE_RECORD_BYTES
  NotAccepted,       // unknown event, or a value that does not fit its fields
};

typedef bool (*EdgeHandlerPlain)(const EdgeArgs& args, EdgeResult& result);
typedef bool (*EdgeHandlerCtx)(void* ctx, const EdgeArgs& args, EdgeResult& result);

inline namespace EDGE_LITE_NS {

class EdgeLite;

// A resource declared in the sketch (dynamic description).
class EdgeLiteResource {
 public:
  // Declare a command: name, input JSON Schema (a JSON object as a string), action class ("read_only", "undoable",
  // "final"; nullptr = final), handler, optional description and delivery preset.
  EdgeLiteResource& command(const char* name, const char* inputSchema, const char* actionClass, EdgeHandlerPlain h,
                            const char* description = nullptr, const char* delivery = nullptr);
  EdgeLiteResource& command(const char* name, const char* inputSchema, const char* actionClass, EdgeHandlerCtx h, void* ctx,
                            const char* description = nullptr, const char* delivery = nullptr);
  EdgeLiteResource& event(const char* name, const char* payloadSchema = nullptr, const char* description = nullptr);
  EdgeLiteResource& state(const char* stateSchema);
  EdgeLiteResource& onDesired(EdgeHandlerPlain h);

  EdgeLiteEmit emit(const char* event, const EdgeFieldsBase& payload);
  EdgeLiteEmit emit(const char* event);
  bool report(const EdgeFieldsBase& state);
  uint8_t index() const { return _index; }

 private:
  friend class EdgeLite;
  EdgeLite* _edge = nullptr;
  uint8_t _index = 0;
};

class EdgeLite {
 public:
  explicit EdgeLite(EdgeTransport& t) : _t(t) {
    _t.onBinary(&EdgeLite::binaryThunk, this);
    _t.onText(&EdgeLite::textThunk, this);  // a text frame on a compact session is invalid_frame (spec 4)
    _t.onDisconnect(&EdgeLite::disconnectThunk, this);
  }

  // --- declarations ---

  // Profile mode: the generated header's kProfile (number, version, hash and its table).
  void useProfile(const EdgeProfileRef& p) { _profile = &p; }
  // Handle a profile command (resource index and command id from the generated header).
  bool onCommand(uint8_t res, uint8_t cmd, EdgeHandlerPlain h) { return addProfileHandler(res, cmd, h, nullptr, nullptr); }
  bool onCommand(uint8_t res, uint8_t cmd, EdgeHandlerCtx h, void* ctx) { return addProfileHandler(res, cmd, nullptr, h, ctx); }
  bool onDesired(uint8_t res, EdgeHandlerPlain h) {
    if (res >= EDGE_LITE_MAX_RESOURCES) return false;
    _res[res].desired = h;
    return true;
  }
  // Dynamic description: declare a resource (resource index = declaration order).
  EdgeLiteResource& device(const char* key, const char* name = nullptr) {
    uint8_t i = _resCount < EDGE_LITE_MAX_RESOURCES ? _resCount++ : EDGE_LITE_MAX_RESOURCES - 1;
    _res[i].key = key;
    _res[i].name = name;
    _res[i].self._edge = this;
    _res[i].self._index = i;
    return _res[i].self;
  }

  // --- running ---

  bool begin(const char* key, const char* host = "router.agentruntime.io", uint16_t port = 443, const char* path = "/v1/edge/connect") {
    if (!key || strlen(key) >= sizeof(_auth) - 8) return false;
    memcpy(_auth, "Bearer ", 7);
    memcpy(_auth + 7, key, strlen(key) + 1);
    _host = host, _port = port, _path = path;
    _boot = (_t.random32() & 0x7FFFFFFF);
    if (_boot == 0) _boot = 1;
    _phase = Phase::Waiting;
    _retryAt = _t.millis();
    return true;
  }
  void setFirmwareVersion(const char* fw) { _fw = fw; }
  // The largest frame body hello announces (max_rx, spec 3.8); it may only lower EDGE_LITE_MAX_RX (0 = that).
  void setMaxRx(uint16_t bytes) { _maxRx = (bytes && bytes < EDGE_LITE_MAX_RX) ? bytes : (uint16_t)EDGE_LITE_MAX_RX; }
  void onStatus(void (*cb)(EdgeLiteStatus, uint8_t code)) { _onStatus = cb; }
  void setLogger(void (*log)(const char* line)) { _log = log; }

  void loop();

  bool ready() const { return _phase == Phase::Ready; }
  bool stopped() const { return _phase == Phase::Stopped; }
  // Every record acknowledged and nothing waiting: the board may sleep.
  bool idle() const {
    if (_phase != Phase::Ready) return false;
    for (const Rec& r : _out)
      if (r.used) return false;
    for (const Drop& d : _drops)
      if (d.used) return false;
    return true;
  }
  // Tell the platform the board sleeps for `seconds` (1 to 7 days), then close. Reconnects after that if awake.
  bool sleep(uint32_t seconds);
  bool accepted(uint8_t res, uint8_t cmd = 0) const {
    if (res >= EDGE_LITE_MAX_RESOURCES || !_res[res].accepted) return false;
    if (cmd == 0) return true;
    return cmd < 64 && ((_res[res].acceptedCmds >> cmd) & 1);
  }
  uint32_t boot() const { return _boot; }
  uint32_t generation() const { return _gen; }
  uint32_t epoch() const { return _epoch; }
  uint16_t heartbeatS() const { return _hbS; }

  // --- records ---

  EdgeLiteEmit emit(uint8_t res, uint8_t ev, const EdgeFieldsBase& payload) { return emitAt(res, ev, &payload); }
  EdgeLiteEmit emit(uint8_t res, uint8_t ev) { return emitAt(res, ev, nullptr); }
  bool report(uint8_t res, const EdgeFieldsBase& state);

 private:
  friend class EdgeLiteResource;
  enum class Phase : uint8_t { Idle, Waiting, Connecting, Hello, Ready, Stopped };
  struct Handler {
    EdgeHandlerPlain plain = nullptr;
    EdgeHandlerCtx withCtx = nullptr;
    void* ctx = nullptr;
    bool call(const EdgeArgs& a, EdgeResult& r) const { return plain ? plain(a, r) : withCtx ? withCtx(ctx, a, r) : false; }
    bool set() const { return plain || withCtx; }
  };
  struct Res {
    const char* key = nullptr;
    const char* name = nullptr;
    const char* stateSchema = nullptr;
    EdgeHandlerPlain desired = nullptr;
    bool accepted = false;
    uint64_t acceptedCmds = 0;
    uint8_t state[EDGE_LITE_STATE_BYTES];
    uint8_t stateLen = 0;
    bool statePending = false, stateEver = false;
    uint32_t stateSentAt = 0, stateAt = 0;
    EdgeLiteResource self;
  };
  struct Cmd {
    uint8_t res = 0, id = 0;
    const char* name = nullptr;
    const char* schema = nullptr;
    const char* cls = nullptr;
    const char* desc = nullptr;
    const char* delivery = nullptr;
    Handler h;
    uint32_t latestSeq = 0;
  };
  struct Ev {
    uint8_t res = 0, id = 0;
    const char* name = nullptr;
    const char* schema = nullptr;
    const char* desc = nullptr;
  };
  struct Answer {
    bool used = false;
    uint8_t ck[8];
    uint32_t seq = 0;
    uint8_t res = 0, cmd = 0;
    bool failed = false, truncated = false;
    uint8_t len = 0;
    uint8_t result[EDGE_LITE_RESULT_INLINE];
  };
  struct Rec {
    bool used = false, sent = false;
    uint32_t gen = 0, boot = 0, hseq = 0;
    uint8_t res = 0, ev = 0, welcome = 0, len = 0;
    uint32_t createdMs = 0, sentAt = 0, retryAt = 0;
    uint8_t payload[EDGE_LITE_RECORD_BYTES];
  };
  struct Drop {
    bool used = false, sent = false, frozen = false;
    uint32_t gen = 0, boot = 0, hseq = 0;
    uint8_t res = 0, ev = 0, nranges = 0, welcome = 0;
    uint32_t count = 0, createdMs = 0, sentAt = 0;
    uint32_t ranges[4][2];
  };
  struct Bucket {
    float tokens = 0, rate = 10, burst = 50;
    uint32_t at = 0;
    bool take(uint32_t now) {
      tokens += (now - at) / 1000.0f * rate;
      if (tokens > burst) tokens = burst;
      at = now;
      if (tokens < 1) return false;
      tokens -= 1;
      return true;
    }
  };

  // ---- helpers ----
  static void binaryThunk(void* ctx, const uint8_t* d, size_t n) { static_cast<EdgeLite*>(ctx)->onFrame(d, n); }
  static void disconnectThunk(void* ctx, int http) { static_cast<EdgeLite*>(ctx)->onDisconnect(http); }
  static void textThunk(void* ctx, const char*, size_t) { static_cast<EdgeLite*>(ctx)->badFrame(); }

  bool addProfileHandler(uint8_t res, uint8_t cmd, EdgeHandlerPlain p, EdgeHandlerCtx c, void* ctx) {
    if (_cmdCount >= EDGE_LITE_MAX_COMMANDS) return false;
    Cmd& k = _cmds[_cmdCount++];
    k.res = res, k.id = cmd, k.h.plain = p, k.h.withCtx = c, k.h.ctx = ctx;
    return true;
  }
  Cmd* findCmd(uint8_t res, uint8_t id) {
    for (uint8_t i = 0; i < _cmdCount; ++i)
      if (_cmds[i].res == res && _cmds[i].id == id) return &_cmds[i];
    return nullptr;
  }
  const EdgeResourceSpec* profileRes(uint8_t res) const {
    if (!_profile) return nullptr;
    for (uint8_t i = 0; i < _profile->resourceCount; ++i)
      if (_profile->resources[i].index == res) return &_profile->resources[i];
    return nullptr;
  }
  const EdgeCommandSpec* profileCmd(uint8_t res, uint8_t id) const {
    const EdgeResourceSpec* r = profileRes(res);
    if (!r) return nullptr;
    for (uint8_t i = 0; i < r->commandCount; ++i)
      if (r->commands[i].id == id) return &r->commands[i];
    return nullptr;
  }
  const EdgeEventSpec* profileEv(uint8_t res, uint8_t id) const {
    const EdgeResourceSpec* r = profileRes(res);
    if (!r) return nullptr;
    for (uint8_t i = 0; i < r->eventCount; ++i)
      if (r->events[i].id == id) return &r->events[i];
    return nullptr;
  }
  bool eventKnown(uint8_t res, uint8_t ev) const {
    if (_profile) return profileEv(res, ev) != nullptr;
    for (uint8_t i = 0; i < _evCount; ++i)
      if (_evs[i].res == res && _evs[i].id == ev) return true;
    return false;
  }
  const EdgeValueSpec* argsSpec(uint8_t res, uint8_t cmd) const {
    const EdgeCommandSpec* c = profileCmd(res, cmd);
    return c ? &c->args : nullptr;
  }
  const EdgeValueSpec* resultSpec(uint8_t res, uint8_t cmd) const {
    const EdgeCommandSpec* c = profileCmd(res, cmd);
    return c ? &c->result : nullptr;
  }
  const EdgeValueSpec* eventSpec(uint8_t res, uint8_t ev) const {
    const EdgeEventSpec* e = profileEv(res, ev);
    return e ? &e->fields : nullptr;
  }
  const EdgeValueSpec* stateSpec(uint8_t res) const {
    const EdgeResourceSpec* r = profileRes(res);
    return (r && r->state.count) ? &r->state : nullptr;
  }
  void status(EdgeLiteStatus s, uint8_t code = 0) {
    if (_onStatus) _onStatus(s, code);
  }
  void logCode(uint8_t level, uint8_t code, uint32_t n);

  // frames
  bool send(uint8_t op, size_t bodyLen);  // body at _tx + 3
  uint8_t* body() { return _tx + 3; }
  static void be16(uint8_t* p, uint16_t v) { p[0] = v >> 8, p[1] = (uint8_t)v; }
  static void be32(uint8_t* p, uint32_t v) { p[0] = v >> 24, p[1] = v >> 16, p[2] = v >> 8, p[3] = (uint8_t)v; }
  static uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
  static uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

  void connectNow();
  void sendHello();
  size_t capabilities(char* out, size_t cap);  // the dynamic capability document; returns its length
  void onFrame(const uint8_t* d, size_t n);
  void badFrame();
  void onWelcome(const uint8_t* b, size_t n);
  void onCommand(const uint8_t* b, size_t n);
  void onRecheckItems(const uint8_t* p, uint8_t count);
  void onEventAck(const uint8_t* b, size_t n);
  void onDesiredFrame(const uint8_t* b, size_t n);
  void onClose(const uint8_t* b, size_t n);
  void onError(const uint8_t* b, size_t n);
  void onDisconnect(int http);
  void refuse(uint32_t seq, uint8_t code);
  void sendAnswer(uint8_t op, uint32_t seq, uint8_t res, uint8_t cmd, uint8_t status, bool failed, bool replayed, bool truncated,
                  const char* err, const uint8_t* result, size_t resultLen);
  Answer* findAnswer(const uint8_t* ck) {
    for (Answer& a : _answers)
      if (a.used && memcmp(a.ck, ck, 8) == 0) return &a;
    return nullptr;
  }
  EdgeLiteEmit emitAt(uint8_t res, uint8_t ev, const EdgeFieldsBase* payload);
  void noteDrop(const Rec& r);
  void flushRecords(uint32_t now);
  bool sendRecord(Rec& r, uint32_t now);
  bool sendDrop(Drop& d, uint32_t now);
  void flushStates(uint32_t now);
  void scheduleRetry(uint32_t minMs);
  uint32_t backoff() {
    uint32_t cap = _failures >= 5 ? 60000u : (2000u << _failures);
    if (cap > 60000u) cap = 60000u;
    if (_failures < 255) ++_failures;
    return cap / 2 + _t.random32() % (cap / 2 + 1);
  }

  EdgeTransport& _t;
  const EdgeProfileRef* _profile = nullptr;
  const char* _host = nullptr;
  const char* _path = nullptr;
  const char* _fw = "";
  uint16_t _port = 443;
  char _auth[300];
  Phase _phase = Phase::Idle;
  uint32_t _retryAt = 0, _phaseAt = 0, _lastRx = 0;
  uint8_t _failures = 0;
  bool _pingSent = false, _slowRetry = false;
  uint32_t _boot = 0, _gen = 0, _epoch = 0, _hseq = 0, _sseq = 0, _highestSeq = 0;
  uint16_t _hbS = 120;
  uint16_t _maxRx = EDGE_LITE_MAX_RX;
  uint8_t _welcomes = 0, _window = 8;
  Bucket _live, _replay;
  void (*_onStatus)(EdgeLiteStatus, uint8_t) = nullptr;
  void (*_log)(const char*) = nullptr;

  Res _res[EDGE_LITE_MAX_RESOURCES];
  uint8_t _resCount = 0;
  Cmd _cmds[EDGE_LITE_MAX_COMMANDS];
  uint8_t _cmdCount = 0;
  Ev _evs[EDGE_LITE_MAX_EVENTS];
  uint8_t _evCount = 0;
  Answer _answers[EDGE_LITE_ANSWERS];
  uint8_t _answerNext = 0;
  Rec _out[EDGE_LITE_OUTBOX_RECORDS];
  Drop _drops[4];
  uint8_t _tx[EDGE_LITE_TX];
};

// ================================================================================================================
// Implementation (inline, header-only).

inline EdgeLiteResource& EdgeLiteResource::command(const char* name, const char* schema, const char* cls, EdgeHandlerPlain h,
                                                   const char* desc, const char* delivery) {
  EdgeLite& e = *_edge;
  if (e._cmdCount < EDGE_LITE_MAX_COMMANDS) {
    uint8_t id = 1;
    for (uint8_t i = 0; i < e._cmdCount; ++i)
      if (e._cmds[i].res == _index) ++id;
    EdgeLite::Cmd& c = e._cmds[e._cmdCount++];
    c.res = _index, c.id = id, c.name = name, c.schema = schema, c.cls = cls, c.desc = desc, c.delivery = delivery;
    c.h.plain = h;
  }
  return *this;
}
inline EdgeLiteResource& EdgeLiteResource::command(const char* name, const char* schema, const char* cls, EdgeHandlerCtx h, void* ctx,
                                                   const char* desc, const char* delivery) {
  command(name, schema, cls, (EdgeHandlerPlain) nullptr, desc, delivery);
  EdgeLite& e = *_edge;
  if (e._cmdCount) e._cmds[e._cmdCount - 1].h.withCtx = h, e._cmds[e._cmdCount - 1].h.ctx = ctx;
  return *this;
}
inline EdgeLiteResource& EdgeLiteResource::event(const char* name, const char* schema, const char* desc) {
  EdgeLite& e = *_edge;
  if (e._evCount < EDGE_LITE_MAX_EVENTS) {
    uint8_t id = 1;
    for (uint8_t i = 0; i < e._evCount; ++i)
      if (e._evs[i].res == _index) ++id;
    EdgeLite::Ev& v = e._evs[e._evCount++];
    v.res = _index, v.id = id, v.name = name, v.schema = schema, v.desc = desc;
  }
  return *this;
}
inline EdgeLiteResource& EdgeLiteResource::state(const char* schema) {
  _edge->_res[_index].stateSchema = schema;
  return *this;
}
inline EdgeLiteResource& EdgeLiteResource::onDesired(EdgeHandlerPlain h) {
  _edge->_res[_index].desired = h;
  return *this;
}
inline EdgeLiteEmit EdgeLiteResource::emit(const char* event, const EdgeFieldsBase& payload) {
  for (uint8_t i = 0; i < _edge->_evCount; ++i)
    if (_edge->_evs[i].res == _index && strcmp(_edge->_evs[i].name, event) == 0) return _edge->emit(_index, _edge->_evs[i].id, payload);
  return EdgeLiteEmit::NotAccepted;
}
inline EdgeLiteEmit EdgeLiteResource::emit(const char* event) {
  for (uint8_t i = 0; i < _edge->_evCount; ++i)
    if (_edge->_evs[i].res == _index && strcmp(_edge->_evs[i].name, event) == 0) return _edge->emit(_index, _edge->_evs[i].id);
  return EdgeLiteEmit::NotAccepted;
}
inline bool EdgeLiteResource::report(const EdgeFieldsBase& s) { return _edge->report(_index, s); }

inline void EdgeLite::logCode(uint8_t level, uint8_t code, uint32_t n) {
#if EDGE_LOG_LEVEL > 0
  if (!_log || level > EDGE_LOG_LEVEL) return;
  char line[24];
  // "edge E<code> <n>": the code tables are in PORTING.md and test/vectors/compact_codes.json.
  char* p = line;
  memcpy(p, "edge E", 6), p += 6;
  uint32_t parts[2] = {code, n};
  for (int k = 0; k < 2; ++k) {
    char tmp[11];
    int t = 0;
    uint32_t v = parts[k];
    do tmp[t++] = (char)('0' + v % 10), v /= 10;
    while (v);
    while (t) *p++ = tmp[--t];
    if (k == 0) *p++ = ' ';
  }
  *p = 0;
  _log(line);
#else
  (void)level, (void)code, (void)n;
#endif
}

inline bool EdgeLite::send(uint8_t op, size_t bodyLen) {
  if (bodyLen > EDGE_LITE_TX - 3) return false;
  _tx[0] = op;
  be16(_tx + 1, (uint16_t)bodyLen);
  return _t.sendBinary(_tx, bodyLen + 3);
}

inline void EdgeLite::loop() {
  uint32_t now = _t.millis();
  switch (_phase) {
    case Phase::Idle:
    case Phase::Stopped:
      return;
    case Phase::Waiting:
      if ((int32_t)(now - _retryAt) >= 0) connectNow();
      break;
    default:
      break;
  }
  _t.poll();
  now = _t.millis();
  if (_phase == Phase::Connecting) {
    if (_t.connected()) {
      _phase = Phase::Hello;
      _phaseAt = now;
      _lastRx = now;
      status(EdgeLiteStatus::Connected);
      sendHello();
    } else if (now - _phaseAt > 30000) {
      _t.close();
      scheduleRetry(0);
    }
  } else if (_phase == Phase::Hello && now - _phaseAt > 30000) {
    _t.close();
    scheduleRetry(0);
  } else if (_phase == Phase::Ready) {
    // Heartbeat (spec 5): ping after H without a frame; dead after H + 30 s.
    uint32_t h = (uint32_t)_hbS * 1000u;
    if (now - _lastRx >= h + 30000u) {
      logCode(2, 8, _hbS);  // heartbeat_timeout
      _t.close();
      status(EdgeLiteStatus::Disconnected);
      scheduleRetry(0);
      return;
    }
    if (now - _lastRx >= h && !_pingSent) {
      send(0x03, 0);
      _pingSent = true;
    }
    flushRecords(now);
    flushStates(now);
  }
}

inline void EdgeLite::connectNow() {
  _phase = Phase::Connecting;
  _phaseAt = _t.millis();
  status(EdgeLiteStatus::Connecting);
  if (!_t.connect(_host, _port, _path, _auth)) scheduleRetry(0);
}

inline void EdgeLite::scheduleRetry(uint32_t minMs) {
  uint32_t wait = _slowRetry ? 150000u + _t.random32() % 150001u : backoff();
  if (minMs) wait = minMs;
  _slowRetry = false;
  _phase = Phase::Waiting;
  _retryAt = _t.millis() + wait;
}

// --- hello ---

namespace edgelite_json {
// A tiny JSON writer that can count instead of writing (the capability document's length goes before it).
struct Out {
  char* p;
  size_t cap, len;
  void c(char ch) {
    if (p && len < cap) p[len] = ch;
    ++len;
  }
  void s(const char* str) {
    while (*str) c(*str++);
  }
  void q(const char* str) {  // a JSON string
    c('"');
    for (; *str; ++str) {
      unsigned char ch = (unsigned char)*str;
      if (ch == '"' || ch == '\\') c('\\'), c((char)ch);
      else if (ch < 0x20) {
        const char* hex = "0123456789abcdef";
        s("\\u00");
        c(hex[ch >> 4]);
        c(hex[ch & 15]);
      } else c((char)ch);
    }
    c('"');
  }
};
}  // namespace edgelite_json

inline size_t EdgeLite::capabilities(char* outBuf, size_t cap) {
  edgelite_json::Out o{outBuf, cap, 0};
  o.s("{\"resources\":[");
  for (uint8_t r = 0; r < _resCount; ++r) {
    if (r) o.c(',');
    o.s("{\"key\":");
    o.q(_res[r].key);
    o.s(",\"resource_type\":\"device\"");
    if (_res[r].name) o.s(",\"name\":"), o.q(_res[r].name);
    bool first = true;
    for (uint8_t i = 0; i < _cmdCount; ++i) {
      const Cmd& c = _cmds[i];
      if (c.res != r) continue;
      o.s(first ? ",\"commands\":{" : ",");
      first = false;
      o.q(c.name);
      o.s(":{\"class\":");
      o.q(c.cls ? c.cls : "final");
      if (c.schema) o.s(",\"input_schema\":"), o.s(c.schema);
      if (c.desc) o.s(",\"description\":"), o.q(c.desc);
      if (c.delivery) o.s(",\"delivery\":"), o.q(c.delivery);
      o.c('}');
    }
    if (!first) o.c('}');
    first = true;
    for (uint8_t i = 0; i < _evCount; ++i) {
      const Ev& e = _evs[i];
      if (e.res != r) continue;
      o.s(first ? ",\"events\":{" : ",");
      first = false;
      o.q(e.name);
      o.c(':');
      o.c('{');
      bool any = false;
      if (e.schema) o.s("\"payload_schema\":"), o.s(e.schema), any = true;
      if (e.desc) o.s(any ? ",\"description\":" : "\"description\":"), o.q(e.desc);
      o.c('}');
    }
    if (!first) o.c('}');
    if (_res[r].stateSchema) o.s(",\"state_schema\":"), o.s(_res[r].stateSchema);
    o.c('}');
  }
  o.s("]}");
  return o.len;
}

inline void EdgeLite::sendHello() {
  uint8_t* b = body();
  size_t cap = EDGE_LITE_TX - 3;
  size_t n = 0;
  b[n++] = 1;  // codec_version
  b[n++] = _profile ? 0x01 : 0x02;
  be16(b + n, EDGE_LITE_HEARTBEAT_S), n += 2;
  be16(b + n, _maxRx), n += 2;
  be32(b + n, _boot), n += 4;
  be32(b + n, 0), n += 4;  // generation: no store
  if (_profile) {
    be32(b + n, _profile->number), n += 4;
    be16(b + n, _profile->version), n += 2;
    memcpy(b + n, _profile->hash, 8), n += 8;
  }
  edgelite::CborWriter w(b + n, cap - n);
  size_t capsLen = _profile ? 0 : capabilities(nullptr, 0);
  w.map(_profile ? 4 : 5);
  w.uint(1);
  w.text(_fw ? _fw : "");
  w.uint(2);
  w.text("edge-arduino/" EDGE_ARDUINO_VERSION);
  w.uint(4);
  w.array(2);
  w.uint(EDGE_LITE_OUTBOX_RECORDS);
  w.uint(0);
  w.uint(5);  // storage block: no persistent store
  w.array(16);
  w.boolean(false);
  for (int i = 0; i < 15; ++i) w.uint(i == 5 ? EDGE_LITE_OUTBOX_RECORDS : 0);
  if (!_profile) {
    w.uint(8);
    w.head(3, capsLen);
    size_t at = n + w.length();
    if (at + capsLen <= cap) {
      capabilities((char*)b + at, capsLen);
      w.raw(b + at, 0);  // the bytes are written in place
      n = at + capsLen;
    } else {
      logCode(1, 3, (uint32_t)(at + capsLen));  // frame_too_large: raise EDGE_LITE_TX
      _phase = Phase::Stopped;
      status(EdgeLiteStatus::InvalidCapabilities, 3);
      return;
    }
  } else {
    n += w.length();
  }
  if (w.overflow()) {
    logCode(1, 3, 0);
    _phase = Phase::Stopped;
    return;
  }
  send(0x01, n);
}

// --- inbound ---

inline void EdgeLite::onFrame(const uint8_t* d, size_t n) {
  // The length must match the message, and only MCP frames (never sent to Lite) may use the extended length.
  if (n < 3) return badFrame();
  uint8_t op = d[0];
  size_t len = rd16(d + 1), hl = 3;
  if (len == 0xFFFF || len != n - hl) return badFrame();
  const uint8_t* b = d + hl;
  _lastRx = _t.millis();
  _pingSent = false;
  if (len > _maxRx) {  // over the max_rx this device announced: refused, the connection stays (spec 3.8)
    logCode(2, 3, (uint32_t)len);
    uint8_t* e = body();
    e[0] = 3, e[1] = 0;  // error frame_too_large
    send(0x06, 2);
    return;
  }
  switch (op) {
    case 0x02:
      onWelcome(b, len);
      break;
    case 0x03:
      send(0x04, 0);
      break;
    case 0x04:
      break;
    case 0x05:
      onClose(b, len);
      break;
    case 0x06:
      onError(b, len);
      break;
    case 0x10:
      onCommand(b, len);
      break;
    case 0x14:
      if (len >= 2) {
        uint8_t count = b[1];
        if (len >= 2 + (size_t)count * 21) onRecheckItems(b + 2, count);
      }
      break;
    case 0x15:
      break;  // journal_ack: no journal in Lite
    case 0x21:
      onEventAck(b, len);
      break;
    case 0x24:
      onDesiredFrame(b, len);
      break;
    default:
      break;  // rekey, ota, mcp: not in Lite
  }
}

// A frame that breaks the framing rules (spec 3.1, 4): error invalid_frame, then close and reconnect.
inline void EdgeLite::badFrame() {
  if (_phase != Phase::Hello && _phase != Phase::Ready) return;
  logCode(1, 1, 0);  // invalid_frame
  uint8_t* b = body();
  b[0] = 1, b[1] = 0;
  send(0x06, 2);
  _t.close();
  status(EdgeLiteStatus::Disconnected, 7);  // protocol_error
  scheduleRetry(0);
}

inline void EdgeLite::onWelcome(const uint8_t* b, size_t n) {
  if (n < 22) return;
  _epoch = rd32(b);
  _gen = rd32(b + 4);
  uint16_t hb = rd16(b + 8);
  _hbS = hb ? hb : 120;
  size_t p = 13;
  _live.rate = b[p] ? b[p] : 10;
  _live.burst = b[p + 1] ? b[p + 1] : 50;
  _replay.rate = b[p + 2] ? b[p + 2] : 20;
  _replay.burst = b[p + 3] ? b[p + 3] : 50;
  _window = b[p + 4] ? b[p + 4] : 8;
  p += 5;
  uint8_t nres = b[p++];
  for (uint8_t i = 0; i < nres && p + 1 <= n; ++i) {
    uint8_t rf = b[p++];
    if (p >= n) return;
    uint8_t na = b[p++];
    if (p + na + 1 > n) return;
    if (i < EDGE_LITE_MAX_RESOURCES) {
      _res[i].accepted = rf & 1;
      _res[i].acceptedCmds = 0;
      for (uint8_t k = 0; k < na; ++k)
        if (b[p + k] < 64) _res[i].acceptedCmds |= (uint64_t)1 << b[p + k];
    }
    p += na;
    uint8_t np = b[p++];
    p += np;
  }
  if (p >= n) return;
  uint8_t nu = b[p++];
  p += (size_t)nu * 3;
  if (p >= n) return;
  uint8_t nrc = b[p++];
  const uint8_t* items = b + p;
  if (p + (size_t)nrc * 21 > n) return;
  p += (size_t)nrc * 21;
  bool first = _phase != Phase::Ready;
  _phase = Phase::Ready;
  _failures = 0;
  ++_welcomes;
  uint32_t now = _t.millis();
  _live.tokens = _live.burst, _live.at = now;
  _replay.tokens = _replay.burst, _replay.at = now;
  // Records go again on this connection; states are reported again.
  for (Rec& r : _out) r.sent = false;
  for (Drop& d : _drops) d.sent = false;
  for (uint8_t i = 0; i < EDGE_LITE_MAX_RESOURCES; ++i)
    if (_res[i].stateEver) _res[i].statePending = true;
  if (first) status(EdgeLiteStatus::Ready);
  onRecheckItems(items, nrc);
}

inline void EdgeLite::refuse(uint32_t seq, uint8_t code) {
  uint8_t* b = body();
  b[0] = code;
  b[1] = 0x01;  // command ref
  be32(b + 2, seq);
  send(0x06, 6);
}

inline void EdgeLite::sendAnswer(uint8_t op, uint32_t seq, uint8_t res, uint8_t cmd, uint8_t status, bool failed, bool replayed,
                                 bool truncated, const char* err, const uint8_t* result, size_t resultLen) {
  uint8_t* b = body();
  size_t n = 0;
  be32(b, seq), n = 4;
  b[n++] = res;
  b[n++] = cmd;
  uint8_t flags = 0;
  if (op == 0x13) {
    b[n++] = status;
  } else {
    flags |= failed ? 1 : 0;
    if (replayed) flags |= 4;
  }
  if (truncated) flags |= 16;
  size_t elen = err ? strlen(err) : 0;
  if (elen > 255) elen = 255;
  if (elen) flags |= 32;
  if (resultLen) flags |= 64;
  b[n++] = flags;
  if (elen) b[n++] = (uint8_t)elen, memcpy(b + n, err, elen), n += elen;
  if (n + resultLen > EDGE_LITE_TX - 3) resultLen = 0, b[n - 1 - (elen ? elen + 1 : 0)] |= 16;
  memcpy(b + n, result, resultLen), n += resultLen;
  send(op, n);
}

inline void EdgeLite::onCommand(const uint8_t* b, size_t n) {
  if (n < 21) return;  // seq, epoch, key, ttl_ms, res, cmd, flags
  uint32_t seq = rd32(b), epoch = rd32(b + 4);
  const uint8_t* ck = b + 8;
  uint16_t ttl = rd16(b + 16);
  uint8_t res = b[18], cmd = b[19], flags = b[20];
  const uint8_t* args = b + 21;
  size_t argsLen = n - 21;
  if (_phase != Phase::Ready || epoch != _epoch) return refuse(seq, 17);  // stale_session
  // Admission deadline: expired when the time since receipt >= ttl_ms. Lite runs a command as it arrives, so only
  // ttl_ms 0 has passed (reliability spec 3.5).
  if (ttl == 0) return refuse(seq, 18);  // expired
  if (seq > _highestSeq) _highestSeq = seq;
  if (Answer* a = findAnswer(ck)) {
    // Already ran (an earlier attempt): answer from the record, without running it again.
    return sendAnswer(0x11, seq, a->res, a->cmd, 0, a->failed, true, a->truncated, nullptr, a->result, a->truncated ? 0 : a->len);
  }
  if (flags & 1) return refuse(seq, 32);  // journal_required: Lite keeps no journal
  Cmd* c = findCmd(res, cmd);
  if (!c || !c->h.set()) return refuse(seq, 30);  // not_accepted
  if ((flags & 2) && c->latestSeq > seq) return refuse(seq, 20);  // superseded
  const EdgeValueSpec* as = argsSpec(res, cmd);
  EdgeArgs a(args, argsLen, as);
  if (as) {  // a profile's required fields must be there (spec 2.3): refused invalid_args, not executed
    for (uint8_t i = 0; i < as->count; ++i)
      if ((as->fields[i].flags & kEdgeFieldRequired) && !a.has(as->fields[i].n)) return refuse(seq, 28);
  }
  EdgeResult r;
  bool ok = c->h.call(a, r);
  if (flags & 2) c->latestSeq = seq;
  uint8_t out[EDGE_LITE_TX / 2];
  const EdgeValueSpec* rs = resultSpec(res, cmd);
  int len = r.write(rs, !rs || !rs->fixed, out, sizeof(out));
  // A result too large for the handler's buffer or a frame is answered without it, result_truncated (spec 3.5.4).
  bool truncated = len == -2 || (len > 0 && (size_t)len > EDGE_LITE_TX - 3 - 7);
  if (truncated) len = 0;
  else if (len < 0) len = 0, ok = false;  // a value that does not fit its field
  Answer& slot = _answers[_answerNext];
  _answerNext = (uint8_t)((_answerNext + 1) % EDGE_LITE_ANSWERS);
  slot.used = true;
  memcpy(slot.ck, ck, 8);
  slot.seq = seq, slot.res = res, slot.cmd = cmd, slot.failed = !ok;
  slot.truncated = truncated || len > EDGE_LITE_RESULT_INLINE;
  slot.len = slot.truncated ? 0 : (uint8_t)len;
  if (!slot.truncated) memcpy(slot.result, out, (size_t)len);
  sendAnswer(0x11, seq, res, cmd, 0, !ok, false, truncated, ok ? nullptr : r.failure(), out, (size_t)len);
}

inline void EdgeLite::onRecheckItems(const uint8_t* p, uint8_t count) {
  for (uint8_t i = 0; i < count; ++i, p += 21) {
    uint32_t seq = rd32(p), gen = rd32(p + 4), boot = rd32(p + 8);
    const uint8_t* ck = p + 12;
    uint8_t tracking = p[20];
    if (gen != _gen) {  // another generation: checked first (reliability spec 4.5)
      sendAnswer(0x13, seq, 255, 255, 4, false, false, false, nullptr, nullptr, 0);  // forgotten
    } else if (Answer* a = findAnswer(ck)) {
      sendAnswer(0x13, seq, a->res, a->cmd, a->failed ? 1 : 0, a->failed, false, a->truncated, nullptr, a->result, a->truncated ? 0 : a->len);
    } else if (tracking == 0 && boot == _boot && seq > _highestSeq) {
      sendAnswer(0x13, seq, 255, 255, 3, false, false, false, nullptr, nullptr, 0);  // not_executed
    } else {
      sendAnswer(0x13, seq, 255, 255, 4, false, false, false, nullptr, nullptr, 0);  // forgotten
    }
  }
}

inline void EdgeLite::onEventAck(const uint8_t* b, size_t n) {
  if (n < 3) return;
  size_t p = 1;
  uint32_t g = _gen, bt = _boot;
  if (b[0] & 1) {
    if (n < 11) return;
    g = rd32(b + 1), bt = rd32(b + 5), p = 9;
  }
  auto remove = [&](uint32_t h) {
    for (Rec& r : _out)
      if (r.used && r.gen == g && r.boot == bt && r.hseq == h) r.used = false;
    for (Drop& d : _drops)
      if (d.used && d.gen == g && d.boot == bt && d.hseq == h) d.used = false;
  };
  if (p >= n) return;
  uint8_t nr = b[p++];
  for (uint8_t i = 0; i < nr && p + 5 <= n; ++i, p += 5) {
    uint32_t first = rd32(b + p);
    for (uint8_t k = 0; k < b[p + 4]; ++k) remove(first + k);
  }
  if (p >= n) return;
  uint8_t nf = b[p++];
  for (uint8_t i = 0; i < nf && p + 5 <= n; ++i, p += 5) {
    logCode(1, b[p + 4], rd32(b + p));  // refused: final, dropped
    remove(rd32(b + p));
  }
}

inline void EdgeLite::onDesiredFrame(const uint8_t* b, size_t n) {
  if (n < 1 || b[0] >= EDGE_LITE_MAX_RESOURCES || !_res[b[0]].desired) return;
  uint8_t res = b[0];
  EdgeArgs desired(b + 1, n - 1, stateSpec(res));
  EdgeResult st;
  _res[res].desired(desired, st);
  if (!st.empty()) report(res, st);
}

inline void EdgeLite::onClose(const uint8_t* b, size_t n) {
  if (n < 2) return;
  uint8_t reason = b[0];
  uint32_t after = (b[1] & 1) && n >= 6 ? rd32(b + 2) : 0;
  _t.close();
  if (reason == 1) {  // revoked
    _phase = Phase::Stopped;
    status(EdgeLiteStatus::Revoked);
    return;
  }
  status(EdgeLiteStatus::Disconnected, reason);
  if (reason == 4 && after) {  // server_shutdown: wait exactly the hint
    _phase = Phase::Waiting;
    _retryAt = _t.millis() + after;
    return;
  }
  scheduleRetry(0);
}

inline void EdgeLite::onError(const uint8_t* b, size_t n) {
  if (n < 2) return;
  uint8_t code = b[0], flags = b[1];
  size_t p = 2;
  uint32_t seq = 0;
  if (flags & 1) {
    if (p + 4 > n) return;
    seq = rd32(b + p), p += 4;
  }
  if (flags & 2) {  // a record: transient (rate_limited, slow_down, unavailable, not_ready); send again later
    if (p >= n) return;
    uint8_t rf = b[p++];
    uint32_t g = _gen, bt = _boot;
    if (rf & 1) {
      if (p + 8 > n) return;
      g = rd32(b + p), bt = rd32(b + p + 4), p += 8;
    }
    if (p + 4 > n) return;
    uint32_t h = rd32(b + p);
    p += 4;
    uint32_t retry = (flags & 4) && p + 4 <= n ? rd32(b + p) : 30000;
    for (Rec& r : _out)
      if (r.used && r.gen == g && r.boot == bt && r.hseq == h) r.sent = false, r.retryAt = _t.millis() + retry;
    return;
  }
  logCode(1, code, seq);
  if (_phase == Phase::Hello) {
    if (code == 42 || code == 43 || code == 44) {  // unknown_profile, profile_mismatch, profile_not_allowed
      _slowRetry = true;
      status(EdgeLiteStatus::ProfileRefused, code);
    } else if (code == 4 || code == 35) {  // invalid_capabilities, invalid_hello: the firmware must change
      _phase = Phase::Stopped;
      status(EdgeLiteStatus::InvalidCapabilities, code);
      _t.close();
    } else if (code == 14) {
      status(EdgeLiteStatus::Unavailable, code);
    }
  }
}

inline void EdgeLite::onDisconnect(int http) {
  if (_phase == Phase::Stopped || _phase == Phase::Waiting) return;
  if (http == 401) status(EdgeLiteStatus::Unauthorized);
  else if (http == 503) status(EdgeLiteStatus::Unavailable);
  else status(EdgeLiteStatus::Disconnected);
  uint32_t ra = _t.retryAfterMs();
  scheduleRetry(http == 503 && ra ? (ra > 60000 ? 60000 : ra) : 0);
}

inline bool EdgeLite::sleep(uint32_t seconds) {
  if (_phase != Phase::Ready || seconds < 1 || seconds > 7u * 24 * 3600) return false;
  be32(body(), seconds);
  send(0x07, 4);
  _t.close();
  _phase = Phase::Waiting;
  _retryAt = _t.millis() + seconds * 1000u;
  status(EdgeLiteStatus::Asleep);
  return true;
}

// --- records ---

inline EdgeLiteEmit EdgeLite::emitAt(uint8_t res, uint8_t ev, const EdgeFieldsBase* payload) {
  if (!eventKnown(res, ev)) return EdgeLiteEmit::NotAccepted;
  uint8_t buf[EDGE_LITE_RECORD_BYTES + 1];
  int len = 0;
  if (payload) {
    len = payload->write(eventSpec(res, ev), false, buf, sizeof(buf));
    if (len == -2 && !payload->overflow()) return EdgeLiteEmit::RejectedSize;
    if (len < 0) return EdgeLiteEmit::NotAccepted;
    if (len > EDGE_LITE_RECORD_BYTES) return EdgeLiteEmit::RejectedSize;
  } else if (const EdgeValueSpec* s = eventSpec(res, ev)) {
    if (s->fixed) {  // an empty fixed value is its presence bitmap
      uint8_t optional = 0;
      for (uint8_t k = 0; k < s->count; ++k)
        if (!(s->fields[k].flags & kEdgeFieldRequired)) ++optional;
        else return EdgeLiteEmit::NotAccepted;
      len = (optional + 7) / 8;
      memset(buf, 0, (size_t)len);
    }
  }
  Rec* slot = nullptr;
  for (Rec& r : _out)
    if (!r.used) {
      slot = &r;
      break;
    }
  if (!slot) {  // overflow drop_oldest: the oldest unsent record of this event, reported in a drop report
    for (Rec& r : _out)
      if (r.res == res && r.ev == ev && !r.sent && (!slot || r.hseq < slot->hseq)) slot = &r;
    if (!slot) return EdgeLiteEmit::RejectedCapacity;
    noteDrop(*slot);
  }
  Rec& r = *slot;
  r.used = true, r.sent = false;
  r.gen = _gen, r.boot = _boot, r.hseq = ++_hseq;
  r.res = res, r.ev = ev, r.welcome = _welcomes, r.len = (uint8_t)len;
  r.createdMs = _t.millis(), r.retryAt = 0;
  memcpy(r.payload, buf, (size_t)len);
  return EdgeLiteEmit::BufferedVolatile;
}

inline void EdgeLite::noteDrop(const Rec& r) {
  for (Drop& d : _drops) {
    if (d.used && !d.frozen && d.res == r.res && d.ev == r.ev) {
      ++d.count;
      if (d.nranges && d.ranges[d.nranges - 1][1] + 1 == r.hseq) {
        d.ranges[d.nranges - 1][1] = r.hseq;
      } else if (d.nranges < 4) {
        d.ranges[d.nranges][0] = d.ranges[d.nranges][1] = r.hseq, ++d.nranges;
      }
      return;
    }
  }
  for (Drop& d : _drops) {
    if (!d.used) {
      d.used = true, d.sent = false, d.frozen = false;
      d.gen = _gen, d.boot = _boot, d.hseq = ++_hseq;
      d.res = r.res, d.ev = r.ev, d.count = 1, d.nranges = 1, d.welcome = _welcomes;
      d.ranges[0][0] = d.ranges[0][1] = r.hseq;
      d.createdMs = _t.millis();
      return;
    }
  }
  logCode(1, 9, r.hseq);  // no room for the drop report: the hole stays
}

inline bool EdgeLite::sendRecord(Rec& r, uint32_t now) {
  uint8_t* b = body();
  size_t n = 1;
  uint8_t flags = 0;
  if (r.gen != _gen || r.boot != _boot) {
    flags |= 1;
    be32(b + n, r.gen), be32(b + n + 4, r.boot), n += 8;
  }
  be32(b + n, r.hseq), n += 4;
  b[n++] = r.res;
  b[n++] = r.ev;
  if (r.welcome != _welcomes) flags |= 2;  // replay: created before this connection's welcome
  uint32_t age = now - r.createdMs;
  if (age > 0) flags |= 4, be32(b + n, age), n += 4;
  if (r.len) flags |= 64, memcpy(b + n, r.payload, r.len), n += r.len;
  b[0] = flags;
  if (!send(0x20, n)) return false;
  r.sent = true, r.sentAt = now;
  return true;
}

inline bool EdgeLite::sendDrop(Drop& d, uint32_t now) {
  uint8_t* b = body();
  size_t n = 1;
  uint8_t flags = 0;
  if (d.gen != _gen || d.boot != _boot) {
    flags |= 1;
    be32(b + n, d.gen), be32(b + n + 4, d.boot), n += 8;
  }
  be32(b + n, d.hseq), n += 4;
  b[n++] = d.res;
  b[n++] = d.ev;
  if (d.welcome != _welcomes) flags |= 2;
  uint32_t age = now - d.createdMs;
  if (age > 0) flags |= 4, be32(b + n, age), n += 4;
  b[n++] = 0;  // overflow
  be32(b + n, d.count), n += 4;
  b[n++] = d.nranges;
  for (uint8_t i = 0; i < d.nranges; ++i) be32(b + n, d.ranges[i][0]), be32(b + n + 4, d.ranges[i][1]), n += 8;
  b[0] = flags;
  if (!send(0x22, n)) return false;
  d.sent = true, d.frozen = true, d.sentAt = now;
  return true;
}

inline void EdgeLite::flushRecords(uint32_t now) {
  uint8_t inflight = 0;
  for (const Rec& r : _out)
    if (r.used && r.sent && now - r.sentAt < 30000) ++inflight;
  for (const Drop& d : _drops)
    if (d.used && d.sent && now - d.sentAt < 30000) ++inflight;
  // Oldest first: by hseq within this boot (earlier boots carry their own ids and go first).
  while (inflight < _window) {
    Rec* next = nullptr;
    for (Rec& r : _out) {
      bool due = r.used && (!r.sent || now - r.sentAt >= 30000) && (r.retryAt == 0 || (int32_t)(now - r.retryAt) >= 0);
      if (due && (!next || r.hseq < next->hseq)) next = &r;
    }
    Drop* drop = nullptr;
    for (Drop& d : _drops)
      if (d.used && (!d.sent || now - d.sentAt >= 30000) && (!next || d.hseq < next->hseq) && (!drop || d.hseq < drop->hseq)) drop = &d;
    if (drop) {
      Bucket& bk = drop->welcome != _welcomes ? _replay : _live;
      if (!bk.take(now) || !sendDrop(*drop, now)) return;
    } else if (next) {
      Bucket& bk = next->welcome != _welcomes ? _replay : _live;
      if (!bk.take(now) || !sendRecord(*next, now)) return;
    } else {
      return;
    }
    ++inflight;
  }
}

inline bool EdgeLite::report(uint8_t res, const EdgeFieldsBase& state) {
  if (res >= EDGE_LITE_MAX_RESOURCES) return false;
  uint8_t buf[EDGE_LITE_STATE_BYTES];
  int len = state.write(stateSpec(res), false, buf, sizeof(buf));
  if (len < 0) return false;
  Res& r = _res[res];
  memcpy(r.state, buf, (size_t)len);
  r.stateLen = (uint8_t)len;
  r.statePending = true;
  r.stateEver = true;
  r.stateAt = _t.millis();
  return true;
}

inline void EdgeLite::flushStates(uint32_t now) {
  for (uint8_t i = 0; i < EDGE_LITE_MAX_RESOURCES; ++i) {
    Res& r = _res[i];
    if (!r.statePending || (r.stateSentAt && now - r.stateSentAt < 1000)) continue;
    uint8_t* b = body();
    size_t n = 2;
    uint8_t flags = 0;
    b[1] = i;
    be32(b + n, ++_sseq), n += 4;
    uint32_t age = now - r.stateAt;
    if (age > 0) flags |= 4, be32(b + n, age), n += 4;
    memcpy(b + n, r.state, r.stateLen), n += r.stateLen;
    b[0] = flags;
    if (!send(0x23, n)) return;
    r.statePending = false;
    r.stateSentAt = now ? now : 1;
  }
}

}  // inline namespace EDGE_LITE_NS

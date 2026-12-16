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

#if defined(EDGE_API_FULL)
#error "Include AgentRuntimeEdge.h (full build) or AgentRuntimeEdgeLite.h (Lite build), not both."
#endif
#define EDGE_API_LITE 1

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <type_traits>

#include "../EdgeApi.h"
#include "../EdgeFields.h"
#include "../EdgeProfile.h"
#include "../EdgeTransport.h"
#include "../EdgeVersion.h"
#include "EdgeLiteConfig.h"
#include "EdgeNeedsFull.h"
#if defined(ARDUINO_ARCH_ESP8266)
#include <pgmspace.h>
#define EDGE_LITE_FLASH PROGMEM
#define EDGE_LITE_FLASH_BYTE(p) ((char)pgm_read_byte(p))
#else
#define EDGE_LITE_FLASH
#define EDGE_LITE_FLASH_BYTE(p) (*(p))
#endif

// Settings are part of the type's name, so two translation units built with different sizes fail to link instead of
// misbehaving (spec 6.5 S6).
#define EDGE_LITE_NAME2(r, c, e, t, o, b, a, i, s, v) lite_r##r##_c##c##_e##e##_t##t##_o##o##_b##b##_a##a##_i##i##_s##s##_v##v
#define EDGE_LITE_NAME(r, c, e, t, o, b, a, i, s, v) EDGE_LITE_NAME2(r, c, e, t, o, b, a, i, s, v)
#define EDGE_LITE_NS                                                                                                  \
  EDGE_LITE_NAME(EDGE_LITE_MAX_RESOURCES, EDGE_LITE_MAX_COMMANDS, EDGE_LITE_MAX_EVENTS, EDGE_LITE_TX,                  \
                 EDGE_LITE_OUTBOX_RECORDS, EDGE_LITE_RECORD_BYTES, EDGE_LITE_ANSWERS, EDGE_LITE_RESULT_INLINE,         \
                 EDGE_LITE_STATE_BYTES, EDGE_LITE_RESULT_BYTES)

namespace edgecodec {
// The names of the compact protocol's error codes (1-50), then its close reasons (from 51), then errors of the
// sketch's own declarations (from 59): the texts onStatus and lastError give, the same as in the full build.
static const char kCodeNames[] EDGE_LITE_FLASH =
    "invalid_frame\0unsupported_version\0frame_too_large\0invalid_capabilities\0unknown_resource\0unknown_command\0"
    "unknown_event\0invalid_event\0invalid_payload\0invalid_state\0payload_too_large\0rate_limited\0slow_down\0"
    "unavailable\0not_ready\0duplicate\0stale_session\0expired\0stale_command\0superseded\0journal_full\0"
    "journal_busy\0storage_failed\0invalid_stage\0invalid_outcome\0invalid_event_id\0stale_generation\0"
    "invalid_args\0busy\0not_accepted\0failed\0journal_required\0unsupported_transport\0unknown_type\0"
    "invalid_hello\0invalid_sleep\0invalid_health\0invalid_ack\0invalid_order\0invalid_ota_status\0"
    "unknown_rekey\0unknown_profile\0profile_mismatch\0profile_not_allowed\0incompatible_profile\0auth_required\0"
    "heartbeat_out_of_range\0hello_timeout\0json_too_deep\0invalid_state_history\0"
    "revoked\0rotated\0replaced\0server_shutdown\0reconfigured\0rekey\0protocol_error\0heartbeat_timeout\0"
    "profile_and_device\0too_many_declarations\0";
static const uint8_t kCloseNames = 50, kProfileAndDevice = 59, kTooManyDeclarations = 60;

// True for a callable that is not a plain function or a lambda without captures.
template <class F, class Plain, class Ctx>
struct Captures {
  static const bool value = !std::is_convertible<F, Plain>::value && !std::is_convertible<F, Ctx>::value;
};
}  // namespace edgecodec

#define EDGE_LITE_CAPTURE                                                                                              \
  "The Lite build takes a function or a lambda without captures ([]). Pass your data as the ctx pointer, use globals, " \
  "or include <AgentRuntimeEdge.h>."

inline namespace EDGE_LITE_NS {

class EdgeClient;

// A resource of the device: declared in the sketch with device(), or one of the profile's.
class EdgeResource {
 public:
  // Declare a command: name, input JSON Schema (a JSON object as a string), action class ("read_only", "undoable",
  // "final"; nullptr = final), handler, optional description and delivery options.
  EdgeResource& command(const char* name, const char* inputSchema, const char* actionClass, EdgeHandler h,
                        const char* description = nullptr, const EdgeCommandOptions& options = EdgeCommandOptions());
  // The same with a handler that gets `ctx` first (an object, a pin number).
  EdgeResource& command(const char* name, const char* inputSchema, const char* actionClass, EdgeCtxHandler h, void* ctx,
                        const char* description = nullptr, const EdgeCommandOptions& options = EdgeCommandOptions());
  template <class F, class = typename std::enable_if<edgecodec::Captures<F, EdgeHandler, EdgeCtxHandler>::value>::type>
  EdgeResource& command(const char*, const char*, const char*, F, const char* = nullptr,
                        const EdgeCommandOptions& = EdgeCommandOptions()) {
    static_assert(edgecodec::NeedsFull<F>::ok, EDGE_LITE_CAPTURE);
    return *this;
  }
  EdgeResource& event(const char* name, const char* payloadSchema = nullptr, const char* description = nullptr,
                      const EdgeEventOptions& options = EdgeEventOptions());
  EdgeResource& state(const char* stateSchema);
  // Handle the desired state set in the cloud: `desired` has only the fields to change. Apply them and return true.
  // Fill `state` to report the device's own reading; left empty, the library reports the last reported state with the
  // desired fields set.
  EdgeResource& onDesired(EdgeHandler h);
  template <class F, class = typename std::enable_if<edgecodec::Captures<F, EdgeHandler, EdgeHandler>::value>::type>
  EdgeResource& onDesired(F) {
    static_assert(edgecodec::NeedsFull<F>::ok, EDGE_LITE_CAPTURE);
    return *this;
  }

  EdgeEmit emit(const char* event, const EdgeFieldsBase& payload);
  EdgeEmit emit(const char* event) { return emit(event, EdgeFields<16>()); }
  bool report(const EdgeFieldsBase& state);
  const char* key() const;
  uint8_t index() const { return _index; }

  // In the full build only.
  template <class K>
  EdgeEmit emit(const char*, const EdgeFieldsBase&, K) {
    static_assert(edgecodec::NeedsFull<K>::ok, EDGE_NEEDS_FULL("An event's idempotency key"));
    return EdgeEmit();
  }
  EDGE_FULL_ONLY(stateHistory, "State history")

 private:
  friend class EdgeClient;
  EdgeClient* _edge = nullptr;
  uint8_t _index = 0;
};

class EdgeClient {
 public:
  explicit EdgeClient(EdgeTransport& t) : _t(t) {
    _t.onBinary(&EdgeClient::binaryThunk, this);
    _t.onText(&EdgeClient::textThunk, this);  // a text frame on a compact session is invalid_frame (spec 4)
    _t.onDisconnect(&EdgeClient::disconnectThunk, this);
  }

  // --- declarations ---

  // Profile mode: announce a published profile (the generated header's kProfile) instead of describing the device in
  // the sketch. Call it first, give its commands their handlers with onCommand, and declare nothing with device().
  void useProfile(const EdgeProfileRef& p) {
    if (_resCount) _declError = edgecodec::kProfileAndDevice;
    _profile = &p;
    for (uint8_t i = 0; i < p.resourceCount; ++i) {
      uint8_t at = p.resources[i].index;
      if (at >= EDGE_LITE_MAX_RESOURCES) {
        _declError = edgecodec::kTooManyDeclarations;
        return;
      }
      _res[at].key = p.resources[i].key;
      _res[at].self._edge = this;
      _res[at].self._index = at;
    }
  }
  // Handle a command of the profile: the resource's index and the command's id from the generated header. False when
  // the profile has no such command (the client then does not start: InvalidCapabilities).
  bool onCommand(uint8_t res, uint8_t cmd, EdgeHandler h) {
    Cmd* c = profileHandler(res, cmd);
    return c && (c->h.plain = h, c->withCtx = 0, true);
  }
  bool onCommand(uint8_t res, uint8_t cmd, EdgeCtxHandler h, void* ctx) {
    Cmd* c = profileHandler(res, cmd);
    return c && (c->h.ctxFn = h, c->h.ctx = ctx, c->withCtx = 1, true);
  }
  template <class F, class = typename std::enable_if<edgecodec::Captures<F, EdgeHandler, EdgeCtxHandler>::value>::type>
  bool onCommand(uint8_t, uint8_t, F) {
    static_assert(edgecodec::NeedsFull<F>::ok, EDGE_LITE_CAPTURE);
    return false;
  }
  // Handle the desired state of a resource of the profile (see EdgeResource::onDesired).
  bool onDesired(uint8_t res, EdgeHandler h) {
    if (res >= EDGE_LITE_MAX_RESOURCES || !_res[res].key) return _declError = 5, false;  // unknown_resource
    _res[res].desired = h, _desiredFrame = &EdgeClient::onDesiredFrame;
    return true;
  }
  template <class F, class = typename std::enable_if<edgecodec::Captures<F, EdgeHandler, EdgeHandler>::value>::type>
  bool onDesired(uint8_t, F) {
    static_assert(edgecodec::NeedsFull<F>::ok, EDGE_LITE_CAPTURE);
    return false;
  }
  // Declare a device resource (resource index = declaration order), or get one declared before or by the profile.
  EdgeResource& device(const char* key, const char* name = nullptr) {
    if (EdgeResource* r = find(key)) return *r;
    if (_profile) _declError = 5;  // unknown_resource
    else if (_resCount >= EDGE_LITE_MAX_RESOURCES) _declError = edgecodec::kTooManyDeclarations;
    uint8_t i = _resCount < EDGE_LITE_MAX_RESOURCES ? _resCount++ : EDGE_LITE_MAX_RESOURCES - 1;
    _res[i].key = key;
    _res[i].name = name;
    _res[i].self._edge = this;
    _res[i].self._index = i;
    return _res[i].self;
  }
  EdgeResource* find(const char* key) {
    int i = indexOf(key);
    return i < 0 ? nullptr : &_res[i].self;
  }

  // --- running ---

  bool begin(const char* key, const char* host = "router.agentruntime.io", uint16_t port = 443, const char* path = "/v1/edge/connect") {
    if (!storeKey(key)) return false;
    _host = host, _port = port, _path = path;
    _boot = (_t.random32() & 0x7FFFFFFF);
    if (_boot == 0) _boot = 1;
    _phase = Phase::Waiting;
    _retryAt = _t.millis();
    return true;
  }
  // Stop and close the connection.
  void end() {
    _phase = Phase::Idle;
    _t.close();
  }
  // Change the key (for example after "Rotate now" in the Console), also after a "revoked" close.
  void setKey(const char* key) {
    if (!storeKey(key) || _phase == Phase::Idle) return;
    _failures = 0;
    _phase = Phase::Waiting;
    _retryAt = _t.millis();
    _t.close();
  }
  void setFirmwareVersion(const char* fw) { _fw = fw; }
  // The largest frame body hello announces (max_rx, spec 3.8); it may only lower EDGE_LITE_MAX_RX (0 = that).
  void setMaxRx(uint16_t bytes) { _maxRx = (bytes && bytes < EDGE_LITE_MAX_RX) ? bytes : (uint16_t)EDGE_LITE_MAX_RX; }
  // Ask the relay for a heartbeat (seconds; the relay keeps it within 30-240; 0 = its default, 120).
  void setHeartbeat(uint16_t seconds) { _hbAsk = seconds; }
  // detail: an error code or close reason as text, "" when there is none. Valid during the call.
  void onStatus(void (*cb)(EdgeStatus status, const char* detail)) { _onStatus = cb; }
  template <class F, class = typename std::enable_if<
                         !std::is_convertible<F, void (*)(EdgeStatus, const char*)>::value>::type>
  void onStatus(F) {
    static_assert(edgecodec::NeedsFull<F>::ok, EDGE_LITE_CAPTURE);
  }
  void setLogger(void (*log)(const char* line)) { _log = log; }

  void loop();

  bool ready() const { return _phase == Phase::Ready; }
  bool stopped() const { return _phase == Phase::Stopped; }
  // Every queued command handled, every record acknowledged and nothing waiting: the board may sleep.
  bool idle() const {
    if (_phase != Phase::Ready || _commandsHandled < _queuedExpected) return false;
    for (const Res& r : _res)
      if (r.statePending) return false;
    for (const Rec& r : _out)
      if (r.used) return false;
    for (const Drop& d : _drops)
      if (d.used) return false;
    return true;
  }
  uint16_t queuedCommands() const { return _queuedExpected; }
  // Tell the platform the board sleeps for `seconds` (1 to 7 days), then close. Waits up to 5 s for idle() first.
  // Records still unacknowledged are lost when the board powers down. Reconnects after `seconds` if awake.
  bool sleep(uint32_t seconds);
  bool accepted(int res, int cmd = 0) const {
    if (res < 0 || res >= EDGE_LITE_MAX_RESOURCES || !_res[res].accepted) return false;
    if (cmd == 0) return true;
    return cmd > 0 && cmd < 64 && ((_res[res].acceptedCmds >> cmd) & 1);
  }
  bool accepted(const char* resourceKey, const char* command = nullptr) const {
    int r = indexOf(resourceKey);
    uint8_t id = command && r >= 0 ? commandId((uint8_t)r, command) : 0;
    return (!command || id) && accepted(r, id);
  }
  // The last error code as text ("" if none).
  const char* lastError() const { return _detail; }
  uint32_t boot() const { return _boot; }
  uint32_t generation() const { return _gen; }
  uint32_t epoch() const { return _epoch; }
  uint16_t heartbeatS() const { return _hbS; }

  // --- records ---

  EdgeEmit emit(uint8_t res, uint8_t ev, const EdgeFieldsBase& payload);
  EdgeEmit emit(uint8_t res, uint8_t ev) { return emit(res, ev, EdgeFields<16>()); }
  bool report(uint8_t res, const EdgeFieldsBase& state);

  // --- in the full build only ---

  template <class K>
  EdgeEmit emit(uint8_t, uint8_t, const EdgeFieldsBase&, K) {
    static_assert(edgecodec::NeedsFull<K>::ok, EDGE_NEEDS_FULL("An event's idempotency key"));
    return EdgeEmit();
  }
  EDGE_FULL_ONLY(enableOta, "Over-the-air updates (enableOta)")
  EDGE_FULL_ONLY(addOtaKey, "Over-the-air updates (addOtaKey)")
  EDGE_FULL_ONLY(onOta, "Over-the-air updates (onOta)")
  EDGE_FULL_ONLY(ota, "Over-the-air updates (ota)")
  EDGE_FULL_ONLY(beginProvisioned, "Provisioning (beginProvisioned)")
  EDGE_FULL_ONLY(enrollmentPending, "Provisioning (enrollmentPending)")
  EDGE_FULL_ONLY(useKeyStore, "Key rotation (useKeyStore)")
  EDGE_FULL_ONLY(keyStore, "Key rotation and provisioning (keyStore)")
  EDGE_FULL_ONLY(http, "Provisioning (http)")
  EDGE_FULL_ONLY(hasKey, "Provisioning (hasKey)")
  EDGE_FULL_ONLY(forgetStoredKey, "Key rotation and provisioning (forgetStoredKey)")
  EDGE_FULL_ONLY(rotatesKeys, "Key rotation (rotatesKeys)")
  EDGE_FULL_ONLY(useStore, "The persistent journal and outbox (useStore)")
  EDGE_FULL_ONLY(useFileStore, "The persistent journal and outbox (useFileStore)")
  EDGE_FULL_ONLY(durableStore, "The persistent journal and outbox (durableStore)")
  EDGE_FULL_ONLY(wipeDurableStore, "The persistent journal and outbox (wipeDurableStore)")
  EDGE_FULL_ONLY(setJournalSlots, "The persistent command journal (setJournalSlots)")
  EDGE_FULL_ONLY(onInterrupted, "The persistent command journal (onInterrupted)")
  EDGE_FULL_ONLY(hasJournal, "The persistent command journal (hasJournal)")
  EDGE_FULL_ONLY(hasPersistentOutbox, "The persistent event outbox (hasPersistentOutbox)")
  EDGE_FULL_ONLY(journalId, "The persistent command journal (journalId)")
  EDGE_FULL_ONLY(journalSlots, "The persistent command journal (journalSlots)")
  EDGE_FULL_ONLY(outboxPersistent, "The persistent event outbox (outboxPersistent)")
  EDGE_FULL_ONLY(budgetLeft, "The persistent event outbox (budgetLeft)")
  EDGE_FULL_ONLY(writeFailures, "The persistent event outbox (writeFailures)")
  EDGE_FULL_ONLY(fallbacksTotal, "The persistent event outbox (fallbacksTotal)")
  EDGE_FULL_ONLY(outboxRam, "The outbox counters (outboxRam)")
  EDGE_FULL_ONLY(droppedTotal, "The outbox counters (droppedTotal)")
  EDGE_FULL_ONLY(storageHealthJson, "The persistent journal and outbox (storageHealthJson)")
  // Lite's outbox has a fixed size: #define EDGE_LITE_OUTBOX_RECORDS before the #include.
  EDGE_FULL_ONLY(setOutboxCapacity, "Changing the outbox size while running (setOutboxCapacity)")
  EDGE_FULL_ONLY(pending, "The list of commands waiting for approval (pending)")
  EDGE_FULL_ONLY(unavailable, "The list of unavailable commands (unavailable)")
  EDGE_FULL_ONLY(endpointId, "The endpoint id (endpointId)")
  EDGE_FULL_ONLY(capabilityDocument, "The capability document as text (capabilityDocument)")

 private:
  friend class EdgeResource;
  enum class Phase : uint8_t { Idle, Waiting, Connecting, Hello, Ready, Stopped };
  struct Handler {
    union {
      EdgeHandler plain = nullptr;
      EdgeCtxHandler ctxFn;
    };
    void* ctx = nullptr;
    bool set() const { return plain != nullptr; }
  };
  struct Res {
    const char* key = nullptr;
    const char* name = nullptr;
    const char* stateSchema = nullptr;
    EdgeHandler desired = nullptr;
    bool accepted = false;
    uint64_t acceptedCmds = 0;
    uint8_t state[EDGE_LITE_STATE_BYTES];
    uint8_t stateLen = 0;
    bool statePending = false, stateEver = false;
    uint32_t stateSentAt = 0, stateAt = 0;
    EdgeResource self;
  };
  struct Cmd {
    Cmd() : res(0), id(0), retryNever(0), withCtx(0), queueS(0), maxTriggerAgeS(0) {}
    uint32_t res : 6, id : 6, retryNever : 1, withCtx : 1, queueS : 18;  // queueS: max_queue_s + 1, 0: not given
    uint32_t maxTriggerAgeS;
    const char* name = nullptr;
    const char* schema = nullptr;
    const char* cls = nullptr;
    const char* desc = nullptr;
    const char* delivery = nullptr;
    Handler h;
    uint32_t latestSeq = 0;
    bool call(const EdgeArgs& a, EdgeResult& r) const {
      return (withCtx ? h.ctxFn(h.ctx, a, r) : h.plain(a, r)) && !r.failure();
    }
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
  static void binaryThunk(void* ctx, const uint8_t* d, size_t n) { static_cast<EdgeClient*>(ctx)->onFrame(d, n); }
  static void disconnectThunk(void* ctx, int http) { static_cast<EdgeClient*>(ctx)->onDisconnect(http); }
  static void textThunk(void* ctx, const char*, size_t) { static_cast<EdgeClient*>(ctx)->badFrame(); }

  int indexOf(const char* key) const {
    for (int i = 0; i < EDGE_LITE_MAX_RESOURCES; ++i)
      if (key && _res[i].key && strcmp(_res[i].key, key) == 0) return i;
    return -1;
  }
  bool storeKey(const char* key) {
    if (!key || strlen(key) >= sizeof(_auth) - 8) return false;
    memcpy(_auth, "Bearer ", 7);
    memcpy(_auth + 7, key, strlen(key) + 1);
    return true;
  }
  // The table entry for a profile command's handler, new or already there.
  Cmd* profileHandler(uint8_t res, uint8_t cmd) {
    if (!profileCmd(res, cmd)) return _declError = 6, nullptr;  // unknown_command
    if (Cmd* c = findCmd(res, cmd)) return c;
    if (_cmdCount >= EDGE_LITE_MAX_COMMANDS) return _declError = edgecodec::kTooManyDeclarations, nullptr;
    Cmd* c = &_cmds[_cmdCount++];
    c->res = res, c->id = cmd;
    return c;
  }
  uint8_t commandId(uint8_t res, const char* name) const {
    if (const EdgeResourceSpec* r = profileRes(res)) {
      for (uint8_t i = 0; i < r->commandCount; ++i)
        if (strcmp(r->commands[i].name, name) == 0) return r->commands[i].id;
      return 0;
    }
    for (uint8_t i = 0; i < _cmdCount; ++i)
      if (_cmds[i].res == res && strcmp(_cmds[i].name, name) == 0) return _cmds[i].id;
    return 0;
  }
  uint8_t eventId(uint8_t res, const char* name) const {
    if (!name) return 0;
    if (const EdgeResourceSpec* r = profileRes(res)) {
      for (uint8_t i = 0; i < r->eventCount; ++i)
        if (strcmp(r->events[i].name, name) == 0) return r->events[i].id;
      return 0;
    }
    for (uint8_t i = 0; i < _evCount; ++i)
      if (_evs[i].res == res && strcmp(_evs[i].name, name) == 0) return _evs[i].id;
    return 0;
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
  // Puts the text of a code (or the HTTP status) into _detail.
  void setError(uint8_t code) {
    const char* p = edgecodec::kCodeNames;
    size_t n = 0;
    while (code > 1) code -= EDGE_LITE_FLASH_BYTE(p++) == 0;
    while (code && n + 1 < sizeof(_detail) && (_detail[n] = EDGE_LITE_FLASH_BYTE(p++))) ++n;
    _detail[n] = 0;
  }
  void status(EdgeStatus s, uint8_t code = 0) {
    if (code) setError(code);
    if (_onStatus) _onStatus(s, code ? _detail : "");
  }
  static char* number(char* p, uint32_t v) {
    char tmp[11];
    int t = 0;
    do tmp[t++] = (char)('0' + v % 10), v /= 10;
    while (v);
    while (t) *p++ = tmp[--t];
    *p = 0;
    return p;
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
  static bool missingRequired(const char* schema, const EdgeArgs& a);
  void mergeState(uint8_t res, const uint8_t* desired, size_t n);
  bool setState(uint8_t res, const uint8_t* state, int len);
  bool finishSleep(uint32_t seconds);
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
  uint16_t _hbS = 120, _hbAsk = 0;
  uint16_t _queuedExpected = 0, _commandsHandled = 0;
  uint8_t _declError = 0;  // a wrong declaration call: the client does not start
  char _detail[28] = "";
  uint32_t _sleepAsk = 0, _sleepAskedAt = 0;
  uint16_t _maxRx = EDGE_LITE_MAX_RX;
  uint8_t _welcomes = 0, _window = 8;
  bool _welcomed = false;
  Bucket _live, _replay;
  void (*_onStatus)(EdgeStatus, const char*) = nullptr;
  void (*_log)(const char*) = nullptr;

  Res _res[EDGE_LITE_MAX_RESOURCES];
  uint8_t _resCount = 0;
  Cmd _cmds[EDGE_LITE_MAX_COMMANDS];
  uint8_t _cmdCount = 0;
  Ev _evs[EDGE_LITE_MAX_EVENTS];
  uint8_t _evCount = 0;
  Answer _answers[EDGE_LITE_ANSWERS];
  uint8_t _answerNext = 0;
  // Set by onDesired() and command(), so a sketch that does not call them does not link what they need.
  void (EdgeClient::*_desiredFrame)(const uint8_t* b, size_t n) = nullptr;
  bool (*_missing)(const char* schema, const EdgeArgs& a) = nullptr;
  Rec _out[EDGE_LITE_OUTBOX_RECORDS];
  Drop _drops[4];
  uint8_t _tx[EDGE_LITE_TX];
};

// ================================================================================================================
// Implementation (inline, header-only).

inline EdgeResource& EdgeResource::command(const char* name, const char* schema, const char* cls, EdgeHandler h,
                                           const char* desc, const EdgeCommandOptions& o) {
  EdgeClient& e = *_edge;
  if (e._profile || e._cmdCount >= EDGE_LITE_MAX_COMMANDS) {
    e._declError = e._profile ? edgecodec::kProfileAndDevice : edgecodec::kTooManyDeclarations;
    return *this;
  }
  uint8_t id = 1;
  for (uint8_t i = 0; i < e._cmdCount; ++i)
    if (e._cmds[i].res == _index) ++id;
  EdgeClient::Cmd& c = e._cmds[e._cmdCount++];
  c.res = _index, c.id = id, c.name = name, c.schema = schema, c.cls = cls, c.desc = desc, c.delivery = o.delivery;
  e._missing = &EdgeClient::missingRequired;
  c.queueS = (uint32_t)(o.maxQueueS + 1) & 0x3FFFF, c.maxTriggerAgeS = o.maxTriggerAgeS, c.retryNever = o.retry != nullptr;
  if ((o.retry && strcmp(o.retry, "never") != 0) || o.maxQueueS < -1 || o.maxQueueS > 86400 || o.maxTriggerAgeS > 86400)
    e._declError = 4;  // invalid_capabilities
  c.h.plain = h;
  return *this;
}
inline EdgeResource& EdgeResource::command(const char* name, const char* schema, const char* cls, EdgeCtxHandler h, void* ctx,
                                           const char* desc, const EdgeCommandOptions& o) {
  uint8_t before = _edge->_cmdCount;
  command(name, schema, cls, (EdgeHandler) nullptr, desc, o);
  if (_edge->_cmdCount > before) {
    EdgeClient::Cmd& c = _edge->_cmds[before];
    c.h.ctxFn = h, c.h.ctx = ctx, c.withCtx = 1;
  }
  return *this;
}
inline EdgeResource& EdgeResource::event(const char* name, const char* schema, const char* desc, const EdgeEventOptions&) {
  EdgeClient& e = *_edge;
  if (e._profile || e._evCount >= EDGE_LITE_MAX_EVENTS) {
    e._declError = e._profile ? edgecodec::kProfileAndDevice : edgecodec::kTooManyDeclarations;
    return *this;
  }
  uint8_t id = 1;
  for (uint8_t i = 0; i < e._evCount; ++i)
    if (e._evs[i].res == _index) ++id;
  EdgeClient::Ev& v = e._evs[e._evCount++];
  v.res = _index, v.id = id, v.name = name, v.schema = schema, v.desc = desc;
  return *this;
}
inline EdgeResource& EdgeResource::state(const char* schema) {
  if (_edge->_profile) _edge->_declError = edgecodec::kProfileAndDevice;
  _edge->_res[_index].stateSchema = schema;
  return *this;
}
inline EdgeResource& EdgeResource::onDesired(EdgeHandler h) {
  _edge->_res[_index].desired = h, _edge->_desiredFrame = &EdgeClient::onDesiredFrame;
  return *this;
}
inline const char* EdgeResource::key() const { return _edge->_res[_index].key; }
inline EdgeEmit EdgeResource::emit(const char* event, const EdgeFieldsBase& payload) {
  return _edge->emit(_index, _edge->eventId(_index, event), payload);
}
inline bool EdgeResource::report(const EdgeFieldsBase& s) { return _edge->report(_index, s); }

inline void EdgeClient::logCode(uint8_t level, uint8_t code, uint32_t n) {
#if EDGE_LOG_LEVEL > 0
  if (!_log || level > EDGE_LOG_LEVEL) return;
  char line[32];
  // "edge E<code> <n>": the code tables are in PORTING.md and test/vectors/compact_codes.json.
  memcpy(line, "edge E", 6);
  char* p = number(line + 6, code);
  *p++ = ' ';
  number(p, n);
  _log(line);
#else
  (void)level, (void)code, (void)n;
#endif
}

inline bool EdgeClient::send(uint8_t op, size_t bodyLen) {
  if (bodyLen > EDGE_LITE_TX - 3) return false;
  _tx[0] = op;
  be16(_tx + 1, (uint16_t)bodyLen);
  return _t.sendBinary(_tx, bodyLen + 3);
}

inline void EdgeClient::loop() {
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
      status(EdgeStatus::Connected);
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
      status(EdgeStatus::Disconnected, edgecodec::kCloseNames + 8);
      scheduleRetry(0);
      return;
    }
    if (now - _lastRx >= h && !_pingSent) {
      send(0x03, 0);
      _pingSent = true;
    }
    flushRecords(now);
    flushStates(now);
    if (_sleepAsk && (idle() || now - _sleepAskedAt >= 5000u)) finishSleep(_sleepAsk);
  }
}

inline void EdgeClient::connectNow() {
  if (_declError) {
    _phase = Phase::Stopped;
    logCode(1, _declError, 0);
    status(EdgeStatus::InvalidCapabilities, _declError);
    return;
  }
  _phase = Phase::Connecting;
  _phaseAt = _t.millis();
  status(EdgeStatus::Connecting);
  if (!_t.connect(_host, _port, _path, _auth)) scheduleRetry(0);
}

inline void EdgeClient::scheduleRetry(uint32_t minMs) {
  uint32_t wait = _slowRetry ? 150000u + _t.random32() % 150001u : backoff();
  if (minMs) wait = minMs;
  _slowRetry = false;
  _phase = Phase::Waiting;
  _retryAt = _t.millis() + wait;
}

// --- hello ---

namespace edgecodec_json {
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
}  // namespace edgecodec_json

inline size_t EdgeClient::capabilities(char* outBuf, size_t cap) {
  edgecodec_json::Out o{outBuf, cap, 0};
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
      char num[11];
      if (c.queueS) number(num, c.queueS - 1), o.s(",\"max_queue_s\":"), o.s(num);
      if (c.retryNever) o.s(",\"retry\":\"never\"");
      if (c.maxTriggerAgeS) number(num, c.maxTriggerAgeS), o.s(",\"max_trigger_age_s\":"), o.s(num);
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

inline void EdgeClient::sendHello() {
  uint8_t* b = body();
  size_t cap = EDGE_LITE_TX - 3;
  size_t n = 0;
  b[n++] = 1;  // codec_version
  b[n++] = _profile ? 0x01 : 0x02;
  be16(b + n, _hbAsk), n += 2;
  be16(b + n, _maxRx), n += 2;
  be32(b + n, _boot), n += 4;
  be32(b + n, 0), n += 4;  // generation: no store
  if (_profile) {
    be32(b + n, _profile->number), n += 4;
    be16(b + n, _profile->version), n += 2;
    memcpy(b + n, _profile->hash, 8), n += 8;
  }
  edgecodec::CborWriter w(b + n, cap - n);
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
      status(EdgeStatus::InvalidCapabilities, 3);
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

inline void EdgeClient::onFrame(const uint8_t* d, size_t n) {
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
      if (_desiredFrame) (this->*_desiredFrame)(b, len);
      break;
    default:
      break;  // rekey, ota, mcp: not in Lite
  }
}

// A frame that breaks the framing rules (spec 3.1, 4): error invalid_frame, then close and reconnect.
inline void EdgeClient::badFrame() {
  if (_phase != Phase::Hello && _phase != Phase::Ready) return;
  logCode(1, 1, 0);  // invalid_frame
  uint8_t* b = body();
  b[0] = 1, b[1] = 0;
  send(0x06, 2);
  _t.close();
  status(EdgeStatus::Disconnected, edgecodec::kCloseNames + 7);  // protocol_error
  scheduleRetry(0);
}

inline void EdgeClient::onWelcome(const uint8_t* b, size_t n) {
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
  _welcomed = true;
  uint32_t now = _t.millis();
  _live.tokens = _live.burst, _live.at = now;
  _replay.tokens = _replay.burst, _replay.at = now;
  // Records go again on this connection; states are reported again.
  for (Rec& r : _out) r.sent = false;
  for (Drop& d : _drops) d.sent = false;
  for (uint8_t i = 0; i < EDGE_LITE_MAX_RESOURCES; ++i)
    if (_res[i].stateEver) _res[i].statePending = true;
  if (first) _queuedExpected = rd16(b + 10), _commandsHandled = 0, _sleepAsk = 0;
  if (first) status(EdgeStatus::Ready);
  onRecheckItems(items, nrc);
}

inline void EdgeClient::refuse(uint32_t seq, uint8_t code) {
  uint8_t* b = body();
  b[0] = code;
  b[1] = 0x01;  // command ref
  be32(b + 2, seq);
  send(0x06, 6);
}

inline void EdgeClient::sendAnswer(uint8_t op, uint32_t seq, uint8_t res, uint8_t cmd, uint8_t status, bool failed, bool replayed,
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

inline void EdgeClient::onCommand(const uint8_t* b, size_t n) {
  if (n < 21) return;  // seq, epoch, key, ttl_ms, res, cmd, flags
  uint32_t seq = rd32(b), epoch = rd32(b + 4);
  const uint8_t* ck = b + 8;
  uint16_t ttl = rd16(b + 16);
  uint8_t res = b[18], cmd = b[19], flags = b[20];
  const uint8_t* args = b + 21;
  size_t argsLen = n - 21;
  ++_commandsHandled;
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
  EdgeArgs a(args, argsLen, as, _profile);
  if (as) {  // a profile's required fields must be there (spec 2.3): refused invalid_args, not executed
    for (uint8_t i = 0; i < as->count; ++i)
      if ((as->fields[i].flags & kEdgeFieldRequired) && !a.has(as->fields[i].n)) return refuse(seq, 28);
    if (!edgecodec::enumsKnown(args, argsLen, *as)) return refuse(seq, 28);
  } else if (c->schema && _missing(c->schema, a)) {
    return refuse(seq, 28);
  }
  EdgeResult r;
  bool ok = c->call(a, r);
  if (flags & 2) c->latestSeq = seq;
  uint8_t out[EDGE_LITE_TX / 2];
  const EdgeValueSpec* rs = resultSpec(res, cmd);
  int len = ok ? r.write(rs, true, out, sizeof(out)) : 0;
  // A result too large for the handler's buffer or a frame is answered without it, result_truncated (spec 3.5.4).
  bool truncated = len == -2 || (len > 0 && (size_t)len > EDGE_LITE_TX - 3 - 7);
  if (truncated) len = 0;
  else if (len < 0) len = 0, ok = false, r.fail("invalid_result");  // a value that does not fit its field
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

inline void EdgeClient::onRecheckItems(const uint8_t* p, uint8_t count) {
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

inline void EdgeClient::onEventAck(const uint8_t* b, size_t n) {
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

inline void EdgeClient::onDesiredFrame(const uint8_t* b, size_t n) {
  if (n < 1 || b[0] >= EDGE_LITE_MAX_RESOURCES || !_res[b[0]].desired) return;
  uint8_t res = b[0];
  const EdgeValueSpec* desiredSpec = stateSpec(res);
  EdgeArgs desired(b + 1, n - 1, desiredSpec, _profile);
  if (desiredSpec && !edgecodec::enumsKnown(b + 1, n - 1, *desiredSpec)) return logCode(1, 10, res);  // invalid_state: ignored
  EdgeResult st;
  bool ok = _res[res].desired(desired, st) && !st.failure();
  if (!st.empty()) report(res, st);
  else if (ok) mergeState(res, b + 1, n - 1);
}

// The last reported state with the desired fields set, reported as the new state.
inline void EdgeClient::mergeState(uint8_t res, const uint8_t* d, size_t n) {
  using namespace edgecodec;
  const uint8_t* old = _res[res].state;
  size_t oldLen = _res[res].stateLen;
  uint8_t out[EDGE_LITE_STATE_BYTES];
  CborWriter w(out, sizeof(out));
  const EdgeValueSpec* spec = stateSpec(res);
  if (spec && spec->fixed) {
    uint8_t optional = 0, oi = 0;
    for (uint8_t i = 0; i < spec->count; ++i)
      if (!(spec->fields[i].flags & kEdgeFieldRequired)) ++optional;
    size_t bits = (optional + 7) / 8, at[2] = {bits, bits};
    const uint8_t* src[2] = {old, d};
    size_t len[2] = {oldLen, n};
    for (size_t i = 0; i < bits; ++i) w.be((i < oldLen ? old[i] : 0) | (i < n ? d[i] : 0), 1);
    for (uint8_t i = 0; i < spec->count; ++i) {
      const EdgeFieldSpec& f = spec->fields[i];
      bool req = f.flags & kEdgeFieldRequired;
      const uint8_t* from = nullptr;
      size_t fromLen = 0;
      for (int k = 0; k < 2; ++k) {  // the desired value last: it wins
        if (at[k] >= len[k] || !(req || ((src[k][oi / 8] >> (oi % 8)) & 1))) continue;
        size_t width = f.type == EdgeT_Str || f.type == EdgeT_Bytes ? 1 + (size_t)src[k][at[k]] : fixedWidth(f.type);
        if (at[k] + width > len[k]) return;
        from = src[k] + at[k], fromLen = width;
        at[k] += width;
      }
      if (from) w.raw(from, fromLen);
      else if (req) return;  // never reported, and not in the desired state
      if (!req) ++oi;
    }
  } else {
    // CBOR maps: the desired pairs, then the old pairs whose key is not among them.
    CborItem m, o;
    CborReader desired(d, n);
    if (!desired.next(m) || m.major != 5) return;
    size_t first = desired.pos();
    uint8_t keep[EDGE_LITE_STATE_BYTES];
    CborWriter kept(keep, sizeof(keep));
    uint64_t count = m.arg;
    CborReader prev(old, oldLen);
    if (prev.next(o) && o.major == 5) {
      for (uint64_t i = 0; i < o.arg; ++i) {
        size_t k = prev.pos();
        if (!prev.skip()) return;
        size_t keyLen = prev.pos() - k;
        if (!prev.skip()) return;
        bool replaced = false;
        CborReader r(d, n);
        r.seek(first);
        for (uint64_t j = 0; j < m.arg; ++j) {
          size_t q = r.pos();
          if (!r.skip()) return;
          if (r.pos() - q == keyLen && memcmp(d + q, old + k, keyLen) == 0) replaced = true;
          if (!r.skip()) return;
        }
        if (!replaced) kept.raw(old + k, prev.pos() - k), ++count;
      }
    }
    w.map((size_t)count);
    w.raw(d + first, n - first);
    w.raw(keep, kept.length());
  }
  if (!w.overflow()) setState(res, out, (int)w.length());
}

// True when the schema's "required" list names a field that is not there (the platform checks the rest of it).
inline bool EdgeClient::missingRequired(const char* s, const EdgeArgs& a) {
  int depth = 0;
  bool list = false;
  for (; *s; ++s) {
    if (*s == '"') {
      const char* name = ++s;
      while (*s && *s != '"') s += s[0] == '\\' && s[1] ? 2 : 1;
      if (!*s) return false;
      size_t n = (size_t)(s - name);
      if (list && depth == 2) {
        char key[64];
        if (n < sizeof(key)) {
          memcpy(key, name, n);
          key[n] = 0;
          if (!a.has(key)) return true;
        }
      } else if (depth == 1 && n == 8 && memcmp(name, "required", 8) == 0) {
        const char* p = s + 1;
        while (*p == ' ' || *p == ':' || *p == '\n' || *p == '\r' || *p == '\t') ++p;
        list = *p == '[';
      }
    } else if (*s == '{' || *s == '[') {
      ++depth;
    } else if (*s == '}' || *s == ']') {
      if (--depth == 1 && list) return false;
    }
  }
  return false;
}

inline void EdgeClient::onClose(const uint8_t* b, size_t n) {
  if (n < 2) return;
  uint8_t reason = b[0];
  uint32_t after = (b[1] & 1) && n >= 6 ? rd32(b + 2) : 0;
  _t.close();
  if (reason == 1) {  // revoked
    _phase = Phase::Stopped;
    status(EdgeStatus::Revoked);
    return;
  }
  status(EdgeStatus::Disconnected, reason >= 1 && reason <= 8 ? edgecodec::kCloseNames + reason : 0);
  if (reason == 4 && after) {  // server_shutdown: wait exactly the hint
    _phase = Phase::Waiting;
    _retryAt = _t.millis() + after;
    return;
  }
  scheduleRetry(0);
}

inline void EdgeClient::onError(const uint8_t* b, size_t n) {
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
  if (code < 1 || code > 50) return;
  if (_phase == Phase::Hello && code >= 42 && code <= 44) {  // unknown_profile, profile_mismatch, profile_not_allowed
    _slowRetry = true;
    status(EdgeStatus::ProfileRefused, code);
  } else if (_phase == Phase::Hello && (code == 4 || code == 35)) {  // invalid_capabilities, invalid_hello
    _phase = Phase::Stopped;  // the firmware must change
    status(EdgeStatus::InvalidCapabilities, code);
    _t.close();
  } else {
    status(EdgeStatus::ServerError, code);
  }
}

inline void EdgeClient::onDisconnect(int http) {
  if (_phase == Phase::Stopped || _phase == Phase::Waiting) return;
  if (http) number(_detail, (uint32_t)http);
  if (_onStatus)
    _onStatus(http == 401 ? EdgeStatus::Unauthorized : http == 503 ? EdgeStatus::Unavailable : EdgeStatus::Disconnected,
              http ? _detail : "");
  uint32_t ra = _t.retryAfterMs();
  scheduleRetry(http == 503 && ra ? (ra > 60000 ? 60000 : ra) : 0);
}

inline bool EdgeClient::sleep(uint32_t seconds) {
  if (_phase != Phase::Ready || seconds < 1 || seconds > 7u * 24 * 3600) return false;
  if (idle()) return finishSleep(seconds);
  _sleepAsk = seconds;
  _sleepAskedAt = _t.millis();
  return true;
}

inline bool EdgeClient::finishSleep(uint32_t seconds) {
  _sleepAsk = 0;
  be32(body(), seconds);
  send(0x07, 4);
  _t.close();
  _phase = Phase::Waiting;
  _retryAt = _t.millis() + seconds * 1000u;
  status(EdgeStatus::Asleep);
  return true;
}

// --- records ---

inline EdgeEmit EdgeClient::emit(uint8_t res, uint8_t ev, const EdgeFieldsBase& payload) {
  if (!eventKnown(res, ev)) return setError(7), EdgeEmit(EdgeEmit::NotAccepted);  // unknown_event
  if (!_boot) return setError(15), EdgeEmit(EdgeEmit::NotAccepted);  // not_ready: before begin()
  if (_welcomed && !accepted(res)) return setError(30), EdgeEmit(EdgeEmit::NotAccepted);
  uint8_t buf[EDGE_LITE_RECORD_BYTES + 1];
  int len = payload.write(eventSpec(res, ev), false, buf, sizeof(buf));
  if (len == -1) return setError(9), EdgeEmit(EdgeEmit::NotAccepted);  // invalid_payload
  if (len < 0 || len > EDGE_LITE_RECORD_BYTES) return setError(11), EdgeEmit(EdgeEmit::RejectedSize);
  Rec* slot = nullptr;
  for (Rec& r : _out)
    if (!r.used) {
      slot = &r;
      break;
    }
  if (!slot) {  // overflow drop_oldest: the oldest unsent record of this event, reported in a drop report
    for (Rec& r : _out)
      if (r.res == res && r.ev == ev && !r.sent && (!slot || r.hseq < slot->hseq)) slot = &r;
    if (!slot) return EdgeEmit::RejectedCapacity;
    noteDrop(*slot);
  }
  Rec& r = *slot;
  r.used = true, r.sent = false;
  r.gen = _gen, r.boot = _boot, r.hseq = ++_hseq;
  r.res = res, r.ev = ev, r.welcome = _welcomes, r.len = (uint8_t)len;
  r.createdMs = _t.millis(), r.retryAt = 0;
  memcpy(r.payload, buf, (size_t)len);
  return EdgeEmit::BufferedVolatile;
}

inline void EdgeClient::noteDrop(const Rec& r) {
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

inline bool EdgeClient::sendRecord(Rec& r, uint32_t now) {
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

inline bool EdgeClient::sendDrop(Drop& d, uint32_t now) {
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

inline void EdgeClient::flushRecords(uint32_t now) {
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

inline bool EdgeClient::report(uint8_t res, const EdgeFieldsBase& state) {
  if (res >= EDGE_LITE_MAX_RESOURCES) return false;
  uint8_t buf[EDGE_LITE_STATE_BYTES];
  return setState(res, buf, state.write(stateSpec(res), false, buf, sizeof(buf)));
}

inline bool EdgeClient::setState(uint8_t res, const uint8_t* state, int len) {
  if (len < 0) return setError(len == -1 ? 10 : 11), false;  // invalid_state, payload_too_large
  Res& r = _res[res];
  memcpy(r.state, state, (size_t)len);
  r.stateLen = (uint8_t)len;
  r.statePending = true;
  r.stateEver = true;
  r.stateAt = _t.millis();
  return true;
}

inline void EdgeClient::flushStates(uint32_t now) {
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

// AgentRuntime Edge device library - protocol core.
// SPDX-License-Identifier: MIT
//
// Board-independent implementation of the Edge device protocol (version 2): capability document with delivery
// policies and event durability, hello/welcome with the session epoch and the device generation, ping/pong, commands
// (epoch check, admission deadline, dedupe in RAM or in the persistent command journal, replay protection,
// latest-wins, stages, acks, recheck outcomes), the acknowledged event outbox (RAM and persistent records, emit()
// outcomes, flash write budget, overflow, drop reports, replay on reconnect), plain and history state, desired state,
// storage health, close hints and reconnect with exponential backoff and jitter. All network access goes through an
// EdgeTransport; persistence through an EdgeDurableStore.
#pragma once

#include <ArduinoJson.h>

#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "EdgeDurableStore.h"
#include "EdgeHttpClient.h"
#include "EdgeKeyStore.h"
#include "EdgeProfile.h"
#include "EdgeTransport.h"

// Largest frame this build sends or accepts. The protocol allows 64 KB; boards with little RAM build with a lower cap
// so that an oversized hello fails before connecting (InvalidCapabilities) instead of running out of memory. Default
// 16 KB on RP2040 (Pico W, Pico 2 W), 8 KB on ESP8266, 64 KB elsewhere. Override with -DEDGE_MAX_FRAME_BYTES=<bytes>.
#ifndef EDGE_MAX_FRAME_BYTES
#if defined(ARDUINO_ARCH_RP2040)
#define EDGE_MAX_FRAME_BYTES (16 * 1024)
#elif defined(ARDUINO_ARCH_ESP8266)
#define EDGE_MAX_FRAME_BYTES (8 * 1024)
#else
#define EDGE_MAX_FRAME_BYTES (64 * 1024)
#endif
#endif
static_assert(EDGE_MAX_FRAME_BYTES >= 1024 && EDGE_MAX_FRAME_BYTES <= 64 * 1024,
              "EDGE_MAX_FRAME_BYTES must be between 1 KB and the protocol's 64 KB");

namespace EdgeProtocol {

// Protocol constants. Ports of this library must keep these values (kMaxFrameBytes may only be lowered, see
// EDGE_MAX_FRAME_BYTES). PORTING.md section 5 lists them with the reliability defaults below.
static const int kProtocolVersion = 2;
static const size_t kProtocolMaxFrameBytes = 64 * 1024;  // per frame, both directions (protocol limit)
static const size_t kMaxFrameBytes = EDGE_MAX_FRAME_BYTES;  // this build's cap, <= kProtocolMaxFrameBytes
static const size_t kMaxDocumentBytes = 128 * 1024;      // capability document
static const size_t kMaxSchemaBytes = 16 * 1024;         // each JSON schema
static const size_t kMaxResources = 32;
static const size_t kMaxCommands = 32;                   // per resource
static const size_t kMaxEvents = 32;                     // per resource
static const uint8_t kJsonNestingLimit = 32;
static const size_t kDedupWindow = 32;                   // volatile command answers remembered per resource
static const uint32_t kEventRatePerSecond = 10;          // live records (welcome.limits.events_per_s)
static const uint32_t kEventBurst = 50;                  // welcome.limits.event_burst
static const uint32_t kReplayRatePerSecond = 20;         // replayed records (welcome.limits.replay_per_s)
static const uint32_t kReplayBurst = 50;                 // welcome.limits.replay_burst
static const uint32_t kEventWindow = 8;                  // unacked records in flight (welcome.limits.event_window)
static const uint32_t kRecordResendMs = 30000;           // an unacked record is sent again after 30 s
static const uint32_t kStateIntervalMs = 1000;           // per resource
static const uint32_t kBackoffMinMs = 1000;
static const uint32_t kBackoffMaxMs = 60000;
static const uint32_t kRetryAfterMaxMs = 60000;          // a 503 Retry-After is followed up to 60 s
static const uint32_t kProfileRefusalMinMs = 150000;     // a refused profile is retried after 150-300 s
static const uint32_t kIdleTimeoutMs = 90000;            // before the welcome: no frame from the server
// Heartbeat (compact protocol spec 5): the client pings after H without a frame (H from the welcome, default 120 s)
// and reconnects when nothing arrives for H + 30 s. The relay sends no pings.
static const uint32_t kHeartbeatDefaultS = 120;
static const uint32_t kHeartbeatSlackMs = 30000;
static const uint32_t kConnectTimeoutMs = 30000;         // handshake not finished
static const uint32_t kMaxSleepSeconds = 7 * 24 * 3600;  // longest sleep frame the server accepts
static const uint32_t kSleepFlushMs = 5000;              // sleep() waits this long for unsent records and answers
static const size_t kMaxQueuedCommands = 16;
static const size_t kMaxPendingAnswers = 16;             // acks and outcomes waiting for the next welcome
static const uint32_t kHealthIntervalMs = 300000;        // health frame at most every 5 minutes
// Command journal (section 4.3).
static const uint8_t kJournalMinSlots = 4;
static const uint8_t kJournalMaxSlots = 64;
static const uint8_t kJournalSlotsNvs = 8;
static const uint8_t kJournalSlotsFile = 16;
static const uint8_t kJournalSlotsFileSmall = 8;        // ESP8266 (about 80 KB of RAM)
static const size_t kJournalEntryBytes = 256;
static const size_t kJournalResultBytes = 192;           // a larger result is stored as null with rt: true
// Event outbox (section 5.2).
static const size_t kMaxRamRecordBytes = 1024;           // largest RAM record buffered while offline
static const size_t kMaxPersistentRecordBytes = 256;
static const uint8_t kOutboxSlotsNvs = 16;
static const uint8_t kOutboxSlotsFile = 64;
static const uint8_t kOutboxSlotsFileSmall = 16;        // ESP8266
static const size_t kMaxDropRanges = 32;                 // ranges in one drop report
static const uint32_t kDropPersistIntervalMs = 60000;    // a coalescing drop report is persisted at most once a minute
// Flash write budget (journal reservations and persistent records together).
static const uint32_t kBudgetPerHourNvs = 60;
static const uint32_t kBudgetBurstNvs = 20;
static const uint32_t kBudgetPerHourFile = 1200;
static const uint32_t kBudgetBurstFile = 60;
static const uint32_t kStorageRetryMs = 60000;           // a failed write marks the store unhealthy for 60 s
// Provisioning: after a definite refusal (bad or used-up key, hardware id not allowed, already provisioned) the next
// try waits 2.5 to 5 minutes; after 429 at least 60 s.
static const uint32_t kProvisionRefusedRetryMs = 300000;
static const uint32_t kProvisionRateLimitedMs = 60000;
static const size_t kMaxHardwareIdBytes = 64;
static const size_t kMaxKeyBytes = 256;  // an endpoint key (are_<endpoint id>_<64 hex>) and room to spare

// Reconnect delay before attempt n+1 after n consecutive failures (n >= 0): a random value in [cap/2, cap] with
// cap = min(60 s, 2^(n+1) s). So 1-2 s, 2-4 s, 4-8 s, 8-16 s, 16-32 s, then 30-60 s. `random` is any 32-bit value.
uint32_t backoffDelayMs(uint8_t failures, uint32_t random);

// True when `name` matches ^[a-z][a-z0-9_]{0,62}$ (resource keys, command names, event names).
bool validName(const char* name);

// The endpoint id inside an endpoint key "are_<endpoint id>_<secret>" (the secret has no underscore), or "" when the
// key does not look like one. MQTT transports use it as the client id.
std::string endpointIdFromKey(const std::string& key);

}  // namespace EdgeProtocol

enum class EdgeStatus {
  Connecting,           // a connection attempt started
  Connected,            // socket open, hello sent, waiting for welcome
  Ready,                // welcome received; commands, events and state flow
  Disconnected,         // the connection dropped; a reconnect is scheduled
  Unauthorized,         // the server refused the key (HTTP 401); retried with backoff
  Unavailable,          // the server could not check the key (HTTP 503); retried with backoff
  Revoked,              // close "revoked": stopped until setKey() changes the key
  InvalidCapabilities,  // the declarations break the capability rules; not connecting (see lastError())
  ServerError,          // the server sent an error frame (detail: code)
  Provisioning,         // asking for this board's own key with the provisioning key (beginProvisioned)
  Provisioned,          // got the key and stored it (detail: endpoint id); connecting next
  ProvisioningRefused,  // the provisioning key was refused (detail: code, for example already_provisioned); retried slowly
  EnrollmentPending,    // waiting until an admin approves the board (HTTP 403 enrollment_pending); retried with backoff
  KeyRotated,           // the platform rotated the endpoint key: the new key is stored and in use (no key in detail)
};

const char* edgeStatusName(EdgeStatus s);

// Command handler: read `args`, do the work, fill `result`, return true. To fail, return false and set
// result["error"] to a short message.
typedef std::function<bool(JsonObject args, JsonObject result)> EdgeCommandHandler;

// Desired-state handler: the cloud wants the keys in `desired` set (only those; a desired state may name some of the
// state's keys). Apply them, then return true. To report the device's own reading afterwards, fill `state`; left
// empty, the library reports the last reported state with the desired keys merged in. Return false when the state
// could not be applied (a filled `state` is still reported, so the cloud sees what the device really has).
typedef std::function<bool(JsonObject desired, JsonObject state)> EdgeDesiredHandler;

// Delivery of a command (section 3 of the reliability spec). Every field is optional: the platform picks the preset
// from the action class (read_only: online_only; undoable: queue_until_expiry; final: confirmed). A declaration can
// only make the preset stricter.
struct EdgeCommandOptions {
  const char* delivery = nullptr;  // "online_only", "queue_until_expiry", "desired_state" or "confirmed"
  int32_t maxQueueS = -1;          // 0-86400; -1: the preset's default. Must be 0 or -1 with online_only.
  const char* tracking = nullptr;  // "journal": track this command in the persistent journal (stricter override)
  const char* retry = nullptr;     // "never": the platform never re-dispatches it on its own (stricter override)
  uint32_t maxTriggerAgeS = 0;     // 1-86400: refused when the run's trigger event is older; 0: no limit
};

// How an event is kept until the platform acknowledges it (section 5.2).
enum class EdgeDurability : uint8_t { Ram, Persistent };
// What emit() does when the event's outbox space is full.
enum class EdgeOverflow : uint8_t { DropOldest, DropNewest };
struct EdgeEventOptions {
  EdgeDurability durability = EdgeDurability::Ram;
  bool fallbackRam = false;  // persistent only: keep in RAM when it cannot be persisted (emit() says so)
  EdgeOverflow overflow = EdgeOverflow::DropOldest;
  uint32_t maxAgeS = 0;      // 1-604800: dropped unsent when older (this boot only); 0: no limit
};
// State history of a resource (section 6.2): off sends only the latest state; ram or persistent send every changed
// report() as an acknowledged history record.
enum class EdgeStateHistory : uint8_t { Off, Ram, Persistent };

// The outcome of emit() (section 5.2). ok() is true when the record is kept until the platform acknowledges it.
struct EdgeEmit {
  enum Outcome : uint8_t {
    Persisted,         // committed to flash; survives power loss
    BufferedVolatile,  // in the RAM outbox (a persistent event only with fallbackRam)
    RejectedCapacity,  // outbox full and overflow drop_newest
    RejectedBudget,    // flash write budget spent; persistent event without fallbackRam
    RejectedSize,      // larger than the largest record that can be kept
    StorageFailed,     // the flash write failed; persistent event without fallbackRam
    RejectedRate,      // over the live event rate while connected and the RAM outbox is full
    NotAccepted,       // unknown event, or a resource the platform did not accept
  };
  Outcome outcome;
  EdgeEmit(Outcome o = NotAccepted) : outcome(o) {}
  bool ok() const { return outcome == Persisted || outcome == BufferedVolatile; }
  const char* name() const;  // "persisted", "buffered_volatile", "rejected_capacity", ...
  bool operator==(Outcome o) const { return outcome == o; }
  bool operator!=(Outcome o) const { return outcome != o; }
};

// An interrupted journal entry found at boot: the board restarted after committing the command's intent and before
// committing its outcome (power cut, crash, watchdog). The resolver may read the hardware and say what happened.
struct EdgeInterrupted {
  const char* id;
  const char* resource;
  const char* command;
  long long seq;
};
struct EdgeVerdict {
  enum Kind : uint8_t { Unknown, Done, Failed } kind = Unknown;
  std::string result;  // JSON object with Done ("" = none)
  std::string error;   // code with Failed
  static EdgeVerdict done(const char* resultJson = nullptr) {
    EdgeVerdict v;
    v.kind = Done;
    v.result = resultJson ? resultJson : "";
    return v;
  }
  static EdgeVerdict failed(const char* code) {
    EdgeVerdict v;
    v.kind = Failed;
    v.error = code && *code ? code : "failed";
    return v;
  }
  static EdgeVerdict unknown() { return EdgeVerdict(); }
};
typedef std::function<EdgeVerdict(const EdgeInterrupted&)> EdgeInterruptedHandler;

class EdgeClient;
class EdgeOta;
class EdgeOtaPlatform;
struct EdgeOtaOffer;

// An optional module that rides on the connection (over-the-air updates, EdgeOta.h). Called from loop() and the
// frame handler: hello() may add fields to hello and its device block, frame() gets frame types the core does not
// know (true when handled), welcome() runs after every welcome, loop() on every loop() call (also while stopped).
class EdgeClientExtension {
 public:
  virtual ~EdgeClientExtension() {}
  virtual void hello(JsonObject hello, JsonObject device, JsonArray features) = 0;
  virtual bool frame(const char* type, JsonDocument& frame) = 0;
  virtual void welcome(bool first) = 0;
  virtual void loop() = 0;
};

class EdgeResource {
 public:
  // Declare a command. `inputSchema` is a JSON Schema (draft 2020-12) object as a string; `actionClass` is
  // "read_only", "undoable" or "final" (nullptr means final, the strictest). `options` sets the delivery policy.
  EdgeResource& command(const char* name, const char* inputSchema, const char* actionClass, EdgeCommandHandler handler,
                        const char* description = nullptr, const EdgeCommandOptions& options = EdgeCommandOptions());
  // Declare an event. `payloadSchema` defaults to {"type":"object"}. `options` sets durability and overflow.
  EdgeResource& event(const char* name, const char* payloadSchema = nullptr, const char* description = nullptr,
                      const EdgeEventOptions& options = EdgeEventOptions());
  // Declare the state schema (a JSON Schema object as a string).
  EdgeResource& state(const char* stateSchema);
  // Keep a history of this resource's state changes (default off: only the latest state is reported).
  EdgeResource& stateHistory(EdgeStateHistory history);
  // Handle the desired state set in the cloud (a workflow, an agent or the Console). It is called from loop() after
  // each desired frame (sent after every welcome and on every change); the library then reports the state. Make it
  // idempotent: the same desired state arrives again after every reconnect.
  EdgeResource& onDesired(EdgeDesiredHandler handler);

  // Record an event. The record goes into the outbox (RAM or flash, per the event's durability) and is sent, and
  // sent again after a reconnect, until the platform acknowledges it. `key` is an optional business idempotency key
  // (the platform drops a second event with the same key). Works offline too. See EdgeEmit for the outcomes.
  EdgeEmit emit(const char* event, JsonVariantConst payload, const char* key = nullptr);
  EdgeEmit emit(const char* event) { return emit(event, JsonVariantConst(), nullptr); }
  EdgeEmit emitJson(const char* event, const char* payloadJson, const char* key = nullptr);

  // Report the current state. Without state history the latest state is kept and sent at most once a second, and
  // again after every reconnect. With state history every changed state becomes a history record. Returns false when
  // the state is not a JSON object or is over the frame cap (or, with history, could not be kept: lastError()).
  bool report(JsonVariantConst state);
  bool reportJson(const char* stateJson);

  const char* key() const { return _key.c_str(); }

 private:
  friend class EdgeClient;
  struct Command {
    std::string name, description, cls, schema;
    std::vector<std::string> required;  // the input schema's "required" list, read once at declaration
    EdgeCommandHandler handler;
    EdgeCommandOptions options;
    std::string delivery, tracking, retry;  // copies of the option strings
  };
  struct Event {
    std::string name, description, schema;
    EdgeEventOptions options;
  };
  struct Answer {
    std::string id;
    std::string frame;  // the ack, without replayed
    long long seq = 0;
  };

  EdgeResource(EdgeClient* client, const char* key, const char* name);
  const Command* findCommand(const char* name) const;
  const Event* findEvent(const char* name) const;
  const Answer* findAnswer(const char* id) const;
  void storeAnswer(const char* id, long long seq, const std::string& frame);

  EdgeClient* _client;
  std::string _key, _name, _stateSchema;
  EdgeStateHistory _history = EdgeStateHistory::Off;
  std::vector<Command> _commands;
  std::vector<Event> _events;
  Answer _answers[EdgeProtocol::kDedupWindow];
  size_t _answerNext = 0;
  EdgeDesiredHandler _onDesired;
  std::string _desired;          // latest desired state (JSON) not yet applied
  bool _desiredPending = false;
  std::string _state;          // latest reported state (JSON), "" if none
  bool _statePending = false;  // not yet sent on the current connection
  bool _stateEverSent = false;
  uint32_t _stateSentAt = 0;
  uint32_t _stateAt = 0;       // when report() was called (age_ms)
  uint32_t _historySentAt = 0;
  bool _historyEverSent = false;
};

class EdgeClient {
 public:
  explicit EdgeClient(EdgeTransport& transport);
  ~EdgeClient();

  // Start. The key is copied. Connects at once (from loop()), then keeps the connection.
  bool begin(const char* key, const char* host = "router.agentruntime.io", uint16_t port = 443,
             const char* path = "/v1/edge/connect");
  // Stop and close the connection.
  void end();
  // Start with provisioning (one key flashed into a batch of boards). The key kept in `store` is used when there is
  // one; otherwise the provisioning key and `hardwareId` (1-64 characters [A-Za-z0-9:_-], unique per board) are traded
  // once for this board's own endpoint key (POST https://host/v1/edge/provision), which is stored before connecting.
  // The provisioning key is never sent on the WebSocket. `store` and `http` must outlive the client.
  bool beginProvisioned(const char* provisioningKey, const char* hardwareId, EdgeKeyStore& store, EdgeHttpClient& http,
                        const char* host = "router.agentruntime.io", uint16_t port = 443,
                        const char* path = "/v1/edge/connect", const char* provisionPath = "/v1/edge/provision");
  // Keep the key in `store` for a board started with begin(key): automated key rotation needs somewhere to write the
  // new key (Phase 5). Call before begin(). A stored key of the same endpoint is used before the compiled-in one,
  // which stays the last fallback. beginProvisioned() always has a store. `store` must outlive the client.
  void useKeyStore(EdgeKeyStore& store) { _store = &store; }
  // Forget the stored keys (factory reset). The next beginProvisioned() provisions again; the platform answers
  // already_provisioned until an admin allows re-provisioning of this board.
  bool forgetStoredKey();
  // True when the client has an endpoint key (given to begin(), stored, or just provisioned).
  bool hasKey() const { return !_key.empty(); }
  // True after a provisioning answer said "pending", until the first welcome.
  bool enrollmentPending() const { return _enrollmentPending; }

  // Where the command journal and the persistent outbox live (EdgeDurableStore.h). Call before begin(); `store` must
  // outlive the client. Without a persistent store the board has no journal (journal-tracked commands are
  // unavailable unless an admin accepts a weaker guarantee) and keeps events in RAM only. AgentRuntimeEdge on ESP32
  // uses NVS by default.
  void useStore(EdgeDurableStore& store) { _dstore = &store; }
  EdgeDurableStore* durableStore() const { return _dstore; }
  // Journal capacity, 4-64 slots (default 8 with NVS, 16 with a file store, 8 on ESP8266). Call before begin().
  void setJournalSlots(uint8_t slots) { _journalSlotsSet = slots; }
  // Outbox capacity: RAM records and bytes, and persistent slots (0-64; default 16 NVS, 64 file store, 16 file store
  // on ESP8266). Call before begin(). RAM defaults: ESP32 64 records / 16 KB, RP2040 32 / 8 KB, ESP8266 16 / 4 KB.
  void setOutboxCapacity(uint16_t ramRecords, uint32_t ramBytes, uint8_t persistentSlots = 255);
  // Resolve interrupted journal entries after a restart (section 4.6). Runs once per interrupted entry, from loop().
  void onInterrupted(EdgeInterruptedHandler handler) { _onInterrupted = handler; }
  // Forget the journal, the outbox and the generation (factory reset of the reliability store). The platform sees a
  // storage reset on the next connect: a new generation, and old unresolved commands answer "forgotten".
  bool wipeDurableStore();

  // Change the key (for example after "Rotate now" in the Console). Resumes after a "revoked" close only when the
  // key differs. With a key store, the key is also stored. Keys the platform rotates automatically need no call:
  // with a key store the client announces "rekey" and stores, switches and confirms new keys itself.
  void setKey(const char* key);
  void setFirmwareVersion(const char* fw) { _fw = fw ? fw : ""; }
  // Ask the relay for a heartbeat (seconds; the relay keeps it within 30-240; 0 = its default, 120). Battery boards
  // ask for more; the client pings after that long without a frame.
  void setHeartbeat(uint16_t seconds) { _heartbeatAskS = seconds; }
  uint32_t heartbeatMs() const { return _heartbeatMs; }
  // The largest frame body hello announces (max_rx, compact protocol spec 3.8): the relay splits welcome, recheck and
  // journal_ack to fit it. It may only lower this build's cap (EDGE_MAX_FRAME_BYTES); 0 = the cap.
  void setMaxRx(uint32_t bytes) {
    _maxRx = (bytes && bytes < EdgeProtocol::kMaxFrameBytes) ? bytes : (uint32_t)EdgeProtocol::kMaxFrameBytes;
  }
  // Announce a published profile instead of the capability document (compact protocol spec 2.5): hello carries
  // profile {number, version, hash} from the generated header's kProfile. Declare the same resources, commands and
  // events with device() as before: the client still dispatches by name and checks the declarations, but they do not
  // go over the air. The platform refuses a profile it does not know (unknown_profile, profile_mismatch,
  // profile_not_allowed: InvalidCapabilities with the code); the client then tries again after 150-300 s.
  void useProfile(const EdgeProfileRef& profile) { _profile = &profile; }

  // Signed over-the-air updates (Phase 5 part C, EdgeOta.h). product: the name compiled into this firmware;
  // publicKeyPem: the workspace's signing public key (ECDSA P-256 PEM); securityVersion: this image's anti-downgrade
  // number. False when the key or product is invalid or the board has no update slot. On ESP32 AgentRuntimeEdge has
  // enableOta(product, pem, securityVersion) with the board's platform built in.
  bool enableOta(const char* product, const char* publicKeyPem, uint32_t securityVersion, EdgeOtaPlatform& platform);
  // A second trusted signing key, for a key changeover. Call after enableOta().
  bool addOtaKey(const char* publicKeyPem);
  // Asked before an offer that passed every check is installed; return false to defer it (the platform offers it
  // again after retryAfterS, default 900). Call after enableOta().
  void onOta(std::function<bool(const EdgeOtaOffer&)> cb, uint32_t retryAfterS = 900);
  EdgeOta* ota() { return _ota; }

  // Declare a device resource. Declare everything before the first loop(); the capability document is sent in hello.
  EdgeResource& device(const char* key, const char* name = nullptr);
  EdgeResource* find(const char* key);

  // Call often from loop(): network, reconnects, commands, records, state.
  void loop();

  bool ready() const { return _phase == Phase::Ready; }
  // Sleepy devices (battery boards). After the welcome the server delivers the commands queued while the board was
  // away; welcome.queued says how many. idle() is true when the client is ready, every one of those commands has
  // been handled, no ack, outcome or stage waits to be sent and every outbox record is acknowledged: the board may
  // sleep now. queuedCommands() is the welcome's count.
  bool idle() const;
  uint32_t queuedCommands() const { return _queuedExpected; }
  // Tell the server the board sleeps for `seconds` (1 to 7 days), then close the connection. Waits up to 5 s for
  // idle() first (unsent records and answers). The platform shows "asleep until about ..." and keeps commands sent
  // meanwhile for callers that queue them. RAM records still unacknowledged are lost when the board powers down
  // (persistent ones survive). If the board stays awake, the client reconnects after `seconds`. False when not ready
  // or the value is out of range.
  bool sleep(uint32_t seconds);
  bool stopped() const { return _phase == Phase::Revoked || _phase == Phase::Invalid; }
  // True when the last welcome accepted the resource (and, if given, the command).
  bool accepted(const char* resourceKey, const char* command = nullptr) const;
  bool pending(const char* resourceKey, const char* command = nullptr) const;
  // True when the last welcome listed the command as unavailable (for example: journal_required on a board without
  // a persistent store).
  bool unavailable(const char* resourceKey, const char* command) const;
  const char* lastError() const { return _lastError.c_str(); }
  const char* endpointId() const { return _endpointId.c_str(); }

  void onStatus(std::function<void(EdgeStatus, const char* detail)> cb) { _onStatus = cb; }
  void setLogger(void (*log)(const char* line)) { _log = log; }

  // The capability document built from the declarations, and its validation ("" when valid).
  std::string capabilityDocument() const;
  std::string validate() const;

  // Storage health (section 5.7): the block sent in hello and in health frames.
  std::string storageHealthJson();
  // Introspection for tests and diagnostics.
  uint32_t retryDelayMs() const { return _waitMs; }
  uint8_t failures() const { return _failures; }
  // Recheck items answered with an outcome since begin().
  uint32_t rechecksAnswered() const { return _rechecksAnswered; }
  // True when this client announces "rekey" (it has a key store).
  bool rotatesKeys() const { return _store != nullptr; }
  size_t eventTokens();
  long long epoch() const { return _epoch; }
  uint32_t generation() const { return _generation; }
  uint32_t boot() const { return _boot; }
  bool hasJournal() const { return _journalOn; }
  bool hasPersistentOutbox() const { return _persistOn; }
  uint8_t journalSlots() const { return _journalSlots; }
  const char* journalId() const { return _journalId.c_str(); }
  // Unacknowledged outbox records: RAM and persistent.
  size_t outboxRam() const;
  size_t outboxPersistent() const;
  uint32_t budgetLeft();
  uint32_t droppedTotal() const { return _droppedTotal; }
  uint32_t fallbacksTotal() const { return _fallbacksTotal; }
  uint32_t writeFailures() const { return _writeFailures; }

#ifdef EDGE_TEST_HOOKS
  // Failure-boundary tests (section 12.1), host builds only. Called at boundaries 3 (frame received), 4 (intent
  // committed), 5 (handler starts), 6 (handler returned) and 7 (outcome committed) of a journal-tracked command with
  // its frame. Return true to drop the connection there; crash by ending the process inside the hook.
  void onTestFault(std::function<bool(int point, JsonObjectConst frame)> hook) { _testFault = hook; }
#endif

 private:
  friend class EdgeResource;
  friend class EdgeOta;
  enum class Phase { Idle, Waiting, Connecting, Hello, Ready, Revoked, Invalid };
  struct Queued {
    std::string frame;
    uint32_t receivedAt;
    bool beforeWelcome;  // arrived before this connection's first welcome
  };

  // Journal (section 4.3). One entry per slot; `used` false = empty.
  struct JEntry {
    bool used = false;
    std::string id, k, r, e;
    long long seq = 0, em = 0;
    uint32_t gen = 0;
    char st = 0;     // x executing, i interrupted, d done, f failed, v verdict
    char vs = 0;     // with v: d or f
    bool rt = false;
    // RAM only.
    bool retired = false, unrecorded = false, resolverAsked = false;
  };
  // Outbox record (section 5.2).
  enum RecKind : uint8_t { RecEvent = 0, RecState = 1, RecDropped = 2 };
  struct Range {
    uint32_t first, last;
  };
  struct Record {
    RecKind kind = RecEvent;
    uint32_t gen = 0, boot = 0, hseq = 0;
    std::string resource, name, key, body;  // body: payload (event) or state (history state)
    std::vector<Range> ranges;              // drop report
    uint32_t count = 0;
    uint8_t reason = 0;                     // 0 overflow, 1 expired, 2 sleep
    bool persistentEvent = false;           // declared persistent (drop reports: covers persistent events)
    int8_t slot = -1;                       // flash slot, -1 in RAM
    bool thisBoot = true;
    uint32_t createdMs = 0;
    uint32_t welcomeSerial = 0;             // _welcomes when created: replay when below the current
    bool sent = false;
    uint32_t sentAt = 0, retryAt = 0;
    bool frozen = false;                    // drop report: sent once, no more coalescing
    bool dirty = false;                     // drop report: persisted copy is older
    uint32_t persistedAt = 0;
    size_t bytes() const { return body.size() + key.size() + resource.size() + name.size() + 48 + ranges.size() * 16; }
  };

  static void textThunk(void* ctx, const char* data, size_t len);
  static void disconnectThunk(void* ctx, int httpStatus);
  void handleText(const char* data, size_t len);
  void handleWelcome(JsonDocument& d);
  void handleDisconnect(int httpStatus);
  void handleCommand(const Queued& q);
  bool runJournaled(JsonDocument& d, EdgeResource* r, const EdgeResource::Command* c, const char* id, long long seq,
                    const std::string& k);
  void applyDesired();
  void answerRecheck(JsonArrayConst items);
  void answerRecheckItem(JsonObjectConst item);
  void startAttempt();
  void loadKeyCandidates(const std::string& compiled);
  bool nextKeyCandidate();
  bool handleRekey(JsonDocument& d);
  void confirmKeyInUse();
  void provisionAttempt();
  void waitBeforeProvisioning(uint32_t minMs, uint32_t capMs);
  void scheduleRetry();
  void dropConnection();
  bool send(JsonDocument& doc);
  bool sendRaw(const std::string& frame);
  void sendAnswer(const std::string& frame);  // ack/outcome: sent now when ready, else after the next welcome
  void sendRefusal(const char* id, const char* code, const char* message);
  void flushAnswers();
  bool finishSleep(uint32_t seconds);
  void flushStates(bool force);
  bool testFault(int point, JsonDocument& frame);
  void status(EdgeStatus s, const char* detail = "");
  void log(const char* fmt, ...);
  void setError(const char* e) { _lastError = e; }

  // Store, journal and outbox (EdgeReliability.cpp).
  void openStore();
  void loadJournal();
  bool saveJournalHeader();
  std::string journalEntryJson(const JEntry& e) const;
  bool writeJournal(uint8_t slot, const JEntry& e);
  int journalFind(const char* id) const;
  long long journalEvictedMax() const;
  long long journalHwm() const;
  int journalReserve(bool& evictsUnretired) const;
  void journalRetire(long long seq);
  long long latestSeq(const std::string& k) const;
  void runResolver();
  void adoptGeneration(uint32_t gen);
  bool storeHealthy();
  void storeFailed();
  void storeOk();
  void refillBudget();
  bool takeBudget(uint32_t n);
  EdgeEmit addRecord(EdgeResource& r, RecKind kind, const char* name, const EdgeEventOptions& opt, std::string body,
                     const char* key);
  bool persistRecord(Record& rec);
  std::string recordJson(const Record& rec) const;
  bool recordFromJson(const std::string& s, Record& rec) const;
  void loadOutbox();
  bool dropOldest(const std::string& resource, const std::string& name, bool persistent);
  void noteDropped(const Record& rec, uint8_t reason);
  void removeRecord(size_t i, bool erase = true);
  int freeOutboxSlot() const;
  size_t ramBytes() const;
  size_t ramCount() const;
  void pumpOutbox();
  bool sendRecord(Record& rec);
  void expireRecords();
  void handleEventAck(JsonDocument& d);
  bool handleRecordError(const char* id, const char* code, uint32_t retryAfterMs);
  void persistDropReports(bool force);
  void sendHealth(bool force);
  std::string degradedList();
  bool takeToken(uint32_t& milli, uint32_t& at, uint32_t perS, uint32_t burst);
  uint32_t nextHseq() { return ++_hseq; }

  EdgeTransport& _t;
  std::vector<EdgeResource*> _resources;
  std::string _key, _auth, _host, _path, _fw, _revokedKey, _lastError, _endpointId;
  uint16_t _port = 443;
  Phase _phase = Phase::Idle;
  uint32_t _phaseAt = 0;      // when the current phase started
  uint32_t _waitMs = 0;       // Waiting: delay before the next attempt
  uint8_t _failures = 0;      // consecutive failed connections since the last welcome
  uint32_t _lastRx = 0;
  uint32_t _heartbeatMs = EdgeProtocol::kHeartbeatDefaultS * 1000u;
  const EdgeProfileRef* _profile = nullptr;
  uint16_t _heartbeatAskS = 0;
  uint32_t _maxRx = (uint32_t)EdgeProtocol::kMaxFrameBytes;
  bool _profileRefused = false;  // the hello's profile was refused: the next attempt waits 150-300 s
  bool _pingSent = false;
  std::string _closeReason;   // reason of the last close frame on this connection
  uint32_t _closeHintMs = 0;  // close server_shutdown: reconnect_after_ms
  bool _closeHint = false;
  std::deque<Queued> _queue;
  std::deque<std::string> _answers;  // acks and outcomes waiting for the next welcome
  JsonDocument _accepted, _pending, _unavailable;
  // Session (section 8.5): the epoch of the last welcome; commands with another epoch are refused.
  long long _epoch = 0;
  bool _admitting = false;  // admission lock: a session change never interleaves with an admission
  bool _running = false;    // a handler runs; a nested loop() runs no other command
  std::string _runningId;   // the command whose handler runs (recheck answers executing)
  uint32_t _sleepAsk = 0, _sleepAskedAt = 0;  // sleep() waiting for unsent records and answers
  long long _maxSeqSeen = 0;  // highest command seq this boot (recheck of volatile commands)
  std::map<std::string, long long> _latest;  // latest-wins: highest executed seq per resource/command
  // Live and replay buckets and the window (welcome.limits).
  uint32_t _eventsPerS = EdgeProtocol::kEventRatePerSecond, _eventBurst = EdgeProtocol::kEventBurst;
  uint32_t _replayPerS = EdgeProtocol::kReplayRatePerSecond, _replayBurst = EdgeProtocol::kReplayBurst;
  uint32_t _window = EdgeProtocol::kEventWindow;
  uint32_t _tokens = EdgeProtocol::kEventBurst * 1000;  // milli-tokens
  uint32_t _tokensAt = 0;
  uint32_t _replayTokens = EdgeProtocol::kReplayBurst * 1000;
  uint32_t _replayTokensAt = 0;
  uint32_t _rechecksAnswered = 0;
  uint32_t _queuedExpected = 0;   // welcome.queued of the current connection
  uint32_t _commandsHandled = 0;  // commands handled since that welcome
  uint32_t _welcomes = 0;         // first welcomes of connections since begin()
  uint32_t _sseq = 0;
  // Identity (section 5.1).
  uint32_t _generation = 0, _boot = 0, _hseq = 0;
  std::string _journalId;
  // Durable store, journal, outbox, budget (section 4.3, 5.2).
  EdgeDurableStore* _dstore = nullptr;
  bool _storeOpen = false, _journalOn = false, _persistOn = false;
  uint8_t _journalSlotsSet = 0, _journalSlots = 0, _persistSlots = 0, _persistSlotsSet = 255;
  uint16_t _ramRecords = 0;
  bool _ramSet = false;
  uint32_t _ramBytes = 0;
  std::vector<JEntry> _journal;
  std::vector<Record> _records;  // in send order: (generation, boot, hseq)
  uint32_t _budgetPerHour = 0, _budgetBurst = 0;
  uint32_t _budgetMilli = 0, _budgetAt = 0;
  uint32_t _storeFailedAt = 0;
  bool _storeFailed = false;
  uint32_t _droppedTotal = 0, _fallbacksTotal = 0, _writeFailures = 0, _evictedUnretired = 0, _refusedTotal = 0;
  bool _journalFullSeen = false, _outboxFullSeen = false;
  std::string _lastDegraded;
  uint32_t _healthAt = 0;
  bool _healthEverSent = false;
  bool _resolverDone = false;
  EdgeInterruptedHandler _onInterrupted;
  // Provisioning (beginProvisioned).
  EdgeKeyStore* _store = nullptr;
  EdgeHttpClient* _http = nullptr;
  std::string _provisioningKey, _hardwareId, _provisionPath;
  bool _needProvision = false;      // no endpoint key yet: the next attempt provisions instead of connecting
  bool _enrollmentPending = false;  // provisioned as "pending": refused connects mean "not approved yet"
  // Key rotation (Phase 5 part D). _candidates are the keys to try, best first: the stored next key, the stored
  // current key, the key given to begin(); a 401 moves to the next one at once. _rekeyReconnect: the server closed
  // with reason "rekey" after we stored a new key: reconnect at once.
  std::vector<std::string> _candidates;
  size_t _candidate = 0;
  bool _rekeyReconnect = false;
  std::function<void(EdgeStatus, const char*)> _onStatus;
  void (*_log)(const char*) = nullptr;
  // Optional module (owned) and its OTA view, set by enableOta().
  EdgeClientExtension* _ext = nullptr;
  EdgeOta* _ota = nullptr;
#ifdef EDGE_TEST_HOOKS
  std::function<bool(int, JsonObjectConst)> _testFault;
#endif
};

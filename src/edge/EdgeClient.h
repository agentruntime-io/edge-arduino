// AgentRuntime Edge device library - protocol core.
// SPDX-License-Identifier: MIT
//
// Board-independent implementation of the Edge device protocol (version 1): capability document, hello/welcome,
// ping/pong, commands with ack, a dedup window of 32 command ids per resource, ttl_ms, events with keys, state,
// desired state (applied, then reported), answers to welcome.recheck from the dedup window, close handling,
// reconnect with exponential backoff and jitter, and the message limits. All network access goes
// through an EdgeTransport.
#pragma once

#include <ArduinoJson.h>

#include <functional>
#include <string>
#include <vector>

#include "EdgeHttpClient.h"
#include "EdgeKeyStore.h"
#include "EdgeTransport.h"

// Largest frame this build sends or accepts. The protocol allows 64 KB; boards with little RAM build with a lower cap
// so that an oversized hello fails before connecting (InvalidCapabilities) instead of running out of memory. Default
// 16 KB on RP2040 (Pico W, Pico 2 W), 64 KB elsewhere. Override with -DEDGE_MAX_FRAME_BYTES=<bytes>.
#ifndef EDGE_MAX_FRAME_BYTES
#if defined(ARDUINO_ARCH_RP2040)
#define EDGE_MAX_FRAME_BYTES (16 * 1024)
#else
#define EDGE_MAX_FRAME_BYTES (64 * 1024)
#endif
#endif
static_assert(EDGE_MAX_FRAME_BYTES >= 1024 && EDGE_MAX_FRAME_BYTES <= 64 * 1024,
              "EDGE_MAX_FRAME_BYTES must be between 1 KB and the protocol's 64 KB");

namespace EdgeProtocol {

// Protocol constants. Ports of this library must keep these values (kMaxFrameBytes may only be lowered, see
// EDGE_MAX_FRAME_BYTES).
static const int kProtocolVersion = 1;
static const size_t kProtocolMaxFrameBytes = 64 * 1024;  // per frame, both directions (protocol limit)
static const size_t kMaxFrameBytes = EDGE_MAX_FRAME_BYTES;  // this build's cap, <= kProtocolMaxFrameBytes
static const size_t kMaxDocumentBytes = 128 * 1024;      // capability document
static const size_t kMaxSchemaBytes = 16 * 1024;         // each JSON schema
static const size_t kMaxResources = 32;
static const size_t kMaxCommands = 32;                   // per resource
static const size_t kMaxEvents = 32;                     // per resource
static const uint8_t kJsonNestingLimit = 32;
static const size_t kDedupWindow = 32;                   // command ids remembered per resource
static const uint32_t kEventRatePerSecond = 10;
static const uint32_t kEventBurst = 50;
static const uint32_t kStateIntervalMs = 1000;           // per resource
static const uint32_t kBackoffMinMs = 1000;
static const uint32_t kBackoffMaxMs = 60000;
static const uint32_t kIdleTimeoutMs = 90000;            // no frame from the server (3 missed pings)
static const uint32_t kConnectTimeoutMs = 30000;         // handshake not finished
static const uint32_t kMaxSleepSeconds = 7 * 24 * 3600;  // longest sleep frame the server accepts
static const size_t kMaxQueuedCommands = 16;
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
  // "read_only", "undoable" or "final" (nullptr means final, the strictest).
  EdgeResource& command(const char* name, const char* inputSchema, const char* actionClass, EdgeCommandHandler handler,
                        const char* description = nullptr);
  // Declare an event. `payloadSchema` defaults to {"type":"object"}.
  EdgeResource& event(const char* name, const char* payloadSchema = nullptr, const char* description = nullptr);
  // Declare the state schema (a JSON Schema object as a string).
  EdgeResource& state(const char* stateSchema);
  // Handle the desired state set in the cloud (a workflow, an agent or the Console). It is called from loop() after
  // each desired frame (sent after every welcome and on every change); the library then reports the state. Make it
  // idempotent: the same desired state arrives again after every reconnect.
  EdgeResource& onDesired(EdgeDesiredHandler handler);

  // Send an event. `key` must be unique per event; nullptr makes one (boot id + counter). Returns false when the
  // event was not sent: not connected, resource not accepted, event not declared, over the rate limit (10/s, burst
  // 50) or over the frame cap (64 KB; 16 KB on RP2040). EdgeClient::lastError() says which.
  bool emit(const char* event, JsonVariantConst payload, const char* key = nullptr);
  bool emit(const char* event) { return emit(event, JsonVariantConst(), nullptr); }
  bool emitJson(const char* event, const char* payloadJson, const char* key = nullptr);

  // Report the current state. The latest state is kept and sent at most once a second, and again after every
  // reconnect. Returns false when the state is not a JSON object or is over the frame cap.
  bool report(JsonVariantConst state);
  bool reportJson(const char* stateJson);

  const char* key() const { return _key.c_str(); }

 private:
  friend class EdgeClient;
  struct Command {
    std::string name, description, cls, schema;
    EdgeCommandHandler handler;
  };
  struct Event {
    std::string name, description, schema;
  };
  struct Answer {
    std::string id, frame;
  };

  EdgeResource(EdgeClient* client, const char* key, const char* name);
  const Command* findCommand(const char* name) const;
  bool hasEvent(const char* name) const;
  const std::string* findAnswer(const char* id) const;
  void storeAnswer(const char* id, const std::string& frame);

  EdgeClient* _client;
  std::string _key, _name, _stateSchema;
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

  // Change the key (for example after "Rotate now" in the Console). Resumes after a "revoked" close only when the
  // key differs. With a key store, the key is also stored. Keys the platform rotates automatically need no call:
  // with a key store the client announces "rekey" and stores, switches and confirms new keys itself.
  void setKey(const char* key);
  void setFirmwareVersion(const char* fw) { _fw = fw ? fw : ""; }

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

  // Call often from loop(): network, reconnects, commands, state.
  void loop();

  bool ready() const { return _phase == Phase::Ready; }
  // Sleepy devices (battery boards). After the welcome the server delivers the commands queued while the board was
  // away; welcome.queued says how many. idle() is true when the client is ready, every one of those commands has
  // been handled and nothing waits to be sent: the board may sleep now. queuedCommands() is the welcome's count.
  bool idle() const;
  uint32_t queuedCommands() const { return _queuedExpected; }
  // Tell the server the board sleeps for `seconds` (1 to 7 days), then close the connection. The platform shows
  // "asleep until about ..." and keeps commands sent meanwhile for callers that queue them. Call it when idle(), right
  // before deep sleep. If the board stays awake, the client reconnects after `seconds`. False when not ready or the
  // value is out of range.
  bool sleep(uint32_t seconds);
  bool stopped() const { return _phase == Phase::Revoked || _phase == Phase::Invalid; }
  // True when the last welcome accepted the resource (and, if given, the command).
  bool accepted(const char* resourceKey, const char* command = nullptr) const;
  bool pending(const char* resourceKey, const char* command = nullptr) const;
  const char* lastError() const { return _lastError.c_str(); }
  const char* endpointId() const { return _endpointId.c_str(); }

  void onStatus(std::function<void(EdgeStatus, const char* detail)> cb) { _onStatus = cb; }
  void setLogger(void (*log)(const char* line)) { _log = log; }

  // The capability document built from the declarations, and its validation ("" when valid).
  std::string capabilityDocument() const;
  std::string validate() const;

  // Introspection for tests and diagnostics.
  uint32_t retryDelayMs() const { return _waitMs; }
  uint8_t failures() const { return _failures; }
  // Rechecked command ids answered from the dedup window since begin().
  uint32_t rechecksAnswered() const { return _rechecksAnswered; }
  // True when this client announces "rekey" (it has a key store).
  bool rotatesKeys() const { return _store != nullptr; }
  size_t eventTokens();

 private:
  friend class EdgeResource;
  friend class EdgeOta;
  enum class Phase { Idle, Waiting, Connecting, Hello, Ready, Revoked, Invalid };
  struct Queued {
    std::string frame;
    uint32_t receivedAt;
  };

  static void textThunk(void* ctx, const char* data, size_t len);
  static void disconnectThunk(void* ctx, int httpStatus);
  void handleText(const char* data, size_t len);
  void handleDisconnect(int httpStatus);
  void handleCommand(const Queued& q);
  void applyDesired();
  void answerRecheck(JsonArrayConst ids);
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
  void flushStates(bool force);
  bool takeEventToken();
  std::string makeEventKey();
  void status(EdgeStatus s, const char* detail = "");
  void log(const char* fmt, ...);
  void setError(const char* e) { _lastError = e; }

  EdgeTransport& _t;
  std::vector<EdgeResource*> _resources;
  std::string _key, _auth, _host, _path, _fw, _revokedKey, _lastError, _endpointId, _bootId;
  uint16_t _port = 443;
  Phase _phase = Phase::Idle;
  uint32_t _phaseAt = 0;      // when the current phase started
  uint32_t _waitMs = 0;       // Waiting: delay before the next attempt
  uint8_t _failures = 0;      // consecutive failed connections since the last welcome
  uint32_t _lastRx = 0;
  std::string _closeReason;   // reason of the last close frame on this connection
  std::vector<Queued> _queue;
  JsonDocument _accepted, _pending;
  uint32_t _tokens = EdgeProtocol::kEventBurst * 1000;  // milli-tokens
  uint32_t _tokensAt = 0;
  uint32_t _eventCounter = 0;
  uint32_t _rechecksAnswered = 0;
  uint32_t _queuedExpected = 0;   // welcome.queued of the current connection
  uint32_t _commandsHandled = 0;  // commands handled since that welcome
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
};

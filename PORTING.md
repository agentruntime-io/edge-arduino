# Porting AgentRuntime Edge: adapters, ports and clients from scratch

The CPU type does not matter. A device connects with an outbound WebSocket over TLS and speaks small JSON messages.
Any device with a network connection, a TLS client, a WebSocket client that can send an `Authorization` header, and
enough memory can be an Edge device.

| Path | For | Effort |
|---|---|---|
| **Use the library** | A board the library already supports (ESP32, Raspberry Pi Pico W, Pico 2 W, ESP8266) | Add the library, write your commands and events |
| **Write an adapter** | An Arduino-style board the library does not support yet | Implement `EdgeTransport`; the protocol core is reused |
| **Port the library** | Another firmware system (ESP-IDF, Zephyr, MicroPython, FreeRTOS) | Translate the protocol core; keep its behaviour identical |
| **Build from scratch** | Any language or system | Implement the protocol in section 3 and pass the checklist in section 4 |

Devices with no network of their own (Zigbee, Bluetooth, LoRa, serial) connect through a gateway that uses one of
these paths.

## 1. What a device needs

| Requirement | Why | Notes |
|---|---|---|
| Network | Outbound connection | Wi-Fi, Ethernet or cellular; outbound port 443 only, no inbound ports |
| TLS 1.2 or newer client | The connection is `wss://` | `router.agentruntime.io` chains to Amazon Root CA 1 (also cross-signed by Starfield Services Root CA G2); both are in `src/edge/EdgeRootCA.h` |
| WebSocket client that can set a request header | The key goes in `Authorization: Bearer …`, never in the URL | Check this first when choosing a WebSocket library |
| JSON encode and decode | Every message is JSON | Messages are at most 64 KB; most are under 1 KB. Nesting up to 32 levels |
| Free RAM | TLS and buffers | Roughly 40 KB or more for TLS on small chips (estimate; measure per board) |
| A millisecond timer | Pings, timeouts, `ttl_ms` | No real-time clock or NTP needed |
| Somewhere to keep the key | It must survive a restart | Flash, a config file, or compiled in for prototypes |
| Somewhere to keep the journal and the outbox (optional) | Journal-tracked commands and persistent events must survive a restart | A few KB of flash with atomic writes (NVS, LittleFS, a file). Without it the board has no journal and keeps events in RAM only |

**Clock.** Command timeouts use relative milliseconds. With the default Arduino-ESP32 core, TLS does not check
certificate dates, so an ESP32 needs no synced clock; production firmware may turn on date checks, and then it needs
NTP before connecting. BearSSL (the TLS of the Arduino-Pico and ESP8266 cores) checks them, so the Pico and ESP8266
adapters set the clock with NTP before their first TLS connect (10 s cap) and fall back to the firmware's build time.

## 2. The library and its adapter boundary

| Part | Files | What it does | Board-specific? |
|---|---|---|---|
| **Protocol core** | `src/edge/EdgeClient.h/.cpp`, `src/edge/EdgeReliability.cpp` | Builds and checks the capability document, runs `hello`/`welcome` with the session epoch, answers `ping`, runs the command receive path (epoch, deadline, dedupe, replay protection, latest-wins, journal), answers rechecks, keeps the event outbox (`emit()` outcomes, budget, overflow, drop reports, replay), sends state, storage health, reconnects with backoff and jitter | No (C++17, ArduinoJson 7) |
| **Durable store** | `src/edge/EdgeDurableStore.h` (interface, `EdgeMemoryStore`), `src/edge/EdgeNvsStore.*` (ESP32 NVS), `src/edge/EdgeFileStore.*` (LittleFS, ESP32, RP2040 and ESP8266) | Journal header, journal and outbox slots, two counters; every save committed before it returns | Yes, one per kind of flash |
| **Transport adapter** | `src/edge/EdgeTransport.h` (interface), `src/edge/EdgeEsp32Transport.*`, `src/edge/EdgePicoTransport.*`, `src/edge/EdgeEsp8266Transport.*`, `src/edge/EdgeEsp32MqttTransport.*` (MQTT) | Opens the TLS WebSocket with the header (or the MQTT connection with the key as password), sends and receives text frames, reports connect and disconnect, gives the time in milliseconds and random numbers | Yes, one per network stack |

The interface:

```cpp
class EdgeTransport {
 public:
  typedef void (*TextHandler)(void* ctx, const char* data, size_t len);
  typedef void (*DisconnectHandler)(void* ctx, int httpStatus);  // 401, 503, … or 0

  virtual bool connect(const char* host, uint16_t port, const char* path,
                       const char* authorizationHeader) = 0;     // may finish later
  virtual bool connected() = 0;                                  // handshake done
  virtual bool sendText(const char* data, size_t len) = 0;
  virtual void poll() = 0;                                       // call often; delivers frames
  virtual void onText(TextHandler cb, void* ctx) = 0;
  virtual void onDisconnect(DisconnectHandler cb, void* ctx) = 0;
  virtual void close() = 0;                                      // must not call the disconnect handler
  virtual uint32_t millis() = 0;
  virtual uint32_t random32();                                   // override with a hardware generator
  virtual uint32_t retryAfterMs() { return 0; }                  // Retry-After of the last refused handshake
  virtual bool ownsKeepalive() { return false; }                 // true for MQTT
};
```

The store interface (`EdgeDurableStore.h`): `persistent()`, `fileStore()`, `open()`, `loadHeader`/`saveHeader`,
`loadSlot`/`saveSlot`/`eraseSlot` for the journal and outbox areas (slots 0-63, records up to 320 bytes),
`loadCounter`/`saveCounter` (0 the boot counter, 1 free for the sketch) and `wipe()`. A save or erase returns true
only once it is committed; a power cut must leave the old or the new record, never half of one.

Rules for adapters:
- `authorizationHeader` is the whole header value (`Bearer are_…`): send it as `Authorization: <value>` without
  adding a prefix. Many WebSocket libraries only offer Basic auth; check that yours can send a raw value or an extra
  header.
- Report a refused handshake through the disconnect handler with its HTTP status (401 wrong or revoked key, 503 the
  platform could not check it), so the core can report it. Use 0 when there is no status. If the adapter can read
  the response headers, return a 503's `Retry-After` from `retryAfterMs()` (arduinoWebSockets cannot: the ESP32 and
  Pico and ESP8266 adapters return 0, and the core then uses its backoff).
- Deliver whole text frames (reassemble fragments). Binary frames are not used.
- Do not reconnect on your own: the core decides when to try again.

**To write an adapter:** implement the interface on the board's network stack and WebSocket client, run the
conformance server (section 4) against it, and open a pull request with the board added to the table in the README
and the checklist results attached.

**ESP32 adapter notes.** It uses Links2004 arduinoWebSockets 2.x: `WebSocketsClient::setAuthorization(const char*)`
writes `Authorization: <value>` into the handshake verbatim (`plainAuthorization` in `WebSocketsClient.cpp`), and
`beginSslWithCA()` gives WiFiClientSecure the pinned roots. That library refuses incoming frames over 15 KB on ESP32
(`WEBSOCKETS_MAX_DATA_SIZE`, fixed in its `WebSockets.h`), so on this adapter a command whose frame is over 15 KB
drops the connection. Keep command arguments small.

**Pico W / Pico 2 W adapter notes.** Same WebSocket library; on RP2040 and RP2350 it uses the Arduino-Pico core's
BearSSL `WiFiClientSecure` with the pinned roots as trust anchors (`setTrustAnchors`). The adapter parses the roots
once into a `BearSSL::X509List` and passes that to `beginSslWithCA()`, because the PEM overload parses a new list on
every connect and never frees it. The TLS client keeps the core's default buffers (`setBufferSizes(16384, 512)` plus
BearSSL overhead): 16,709 bytes in, enough for a full 16 KB TLS record, so the server need not negotiate smaller
records; 597 bytes out, so larger frames go out as several records. arduinoWebSockets creates the TLS client and
connects in the same call, so an adapter cannot change these sizes without patching it. Random numbers come from `rp2040.hwrand32()`. Builds for RP2040 cap frames at 16 KB
(`EDGE_MAX_FRAME_BYTES`, see `EdgeClient.h`); the incoming limit is the WebSocket library's 15 KB, as on ESP32. The
sketch owns Wi-Fi and must call `edge.loop()` from one core only.

**ESP8266 adapter notes.** Same WebSocket library on the ESP8266 Arduino core 3.1 (BearSSL `WiFiClientSecure`), built
like the Pico adapter: the pinned roots are parsed once into a `BearSSL::X509List` and passed to `beginSslWithCA()`,
so arduinoWebSockets calls `setTrustAnchors()`. The list is never null, so the library's `setInsecure()` fallback (no
CA, no fingerprint) is never reached; a root list that fails to parse makes every handshake fail. On ESP8266 constants
live in RAM unless marked `PROGMEM`, so `EdgeRootCA.h` keeps the roots in flash there and the adapter copies them to
the heap only while it parses them (2.6 KB saved for the whole run). The clock is set with `configTime()` (SNTP, UTC)
before the first TLS connect, with the same 10 s cap and build-time fallback as the Pico adapter. The TLS client keeps
the core's default buffers, 16,709 bytes in and 837 out: the router's AWS load balancer does not do the Maximum
Fragment Length extension, so the receive buffer must hold a full 16 KB record. Random numbers come from
`ESP.random()` (the hardware generator). ESP8266 builds cap frames at 8 KB and use smaller store defaults (8 journal
slots, 16 persistent outbox slots, a RAM outbox of 16 records / 4 KB); about 40 KB of heap is left after Wi-Fi for TLS,
the frames and the sketch. Over-the-air updates, MQTT and `beginProvisioned()` are ESP32 only. The sketch owns Wi-Fi
(the example also calls `WiFi.persistent(false)` so the credentials are not rewritten to flash on every connect).
`test/board/ReliabilityDevice` is the reliability checks' test device (RC1-RC10) as a sketch for ESP8266 and ESP32:
a board restart replaces the host runner's process restart.

## 3. The protocol (version 2)

Implement it exactly; the server does not adapt to clients. When porting the library, keep the protocol core's
behaviour identical: the same backoff, dedup window, journal and outbox rules, timeouts, limits and message shapes
(the constants are in section 5). Port the core first, then the transport. Version 2 replaced version 1 in one step
(the Edge reliability spec, section 13): the server answers a `v: 1` hello with `error unsupported_version` and a
close. The paths `/v1/edge/connect`, `/v1/edge/mqtt` and the MQTT topics `edge/v1/…` keep their names: they version
the API and the topic layout, not the frames.

**Connect.** `GET wss://router.agentruntime.io/v1/edge/connect` with `Authorization: Bearer <key>`. Never put the key
in the URL. A 401 means the key is wrong or revoked, a 503 that the platform could not check it; back off and retry
on both. A 503 with `Retry-After` (a router that is shutting down) means: wait that long, at most 60 s.

**Messages.** Text frames, each a JSON object with `"v":2`, a `type` and, where needed, an `id`. Ignore frames with
another `v` and frame types you do not know.

| Step | You send | You receive |
|---|---|---|
| After connecting | `{"v":2,"type":"hello","fw":"…","device":{…},"capabilities":{…}}` | `{"v":2,"type":"welcome","endpoint_id":"ep_…","epoch":7,"generation":1,"accepted":{…},"pending":{…},"limits":{…}}` |
| After H seconds with no frame received (WebSocket; H = `welcome.heartbeat_s`, default 120) | `{"v":2,"type":"ping"}` | `{"v":2,"type":"pong"}` |
| A command arrives | stages (journal-tracked only), then `{"v":2,"type":"ack","id":"…","status":"done","result":{…}}` or a refusal | `{"v":2,"type":"command","id":"cmd_…","seq":41,"epoch":7,"resource":"relay1","command":"set_relay","args":{…},"ttl_ms":10000,"journal":true,"order":"latest"}` |
| A journal-tracked command runs | `{"v":2,"type":"stage","id":"…","stage":"received"}`, then `…"stage":"executing"}` | |
| A command is refused before it ran | `{"v":2,"type":"error","code":"stale_session","message":"…","id":"cmd_…"}` | |
| Something happened | `{"v":2,"type":"event","id":"1.12.40","resource":"relay1","event":"button_pressed","payload":{…},"age_ms":120,"replay":false}` (optional `key`) | `{"v":2,"type":"event_ack","ids":["1.12.40"],"refused":[{"id":"…","code":"…"}]}` |
| Records were dropped | `{"v":2,"type":"events_dropped","id":"1.12.52","resource":"relay1","event":"button_pressed","ranges":[[41,47]],"count":7,"reason":"overflow","replay":false}` | `event_ack` |
| State changed | `{"v":2,"type":"state","resource":"relay1","state":{…},"sseq":3,"age_ms":0}` | |
| State changed (resource with state history) | `{"v":2,"type":"state","id":"1.12.53","history":true,"resource":"relay1","state":{…},"replay":false}` | `event_ack` |
| A desired state is set (after every `welcome` and on every change) | apply it, then report the state | `{"v":2,"type":"desired","resource":"relay1","state":{"relay":true}}` |
| Outcomes the platform does not know | one `{"v":2,"type":"outcome","id","seq","status",…}` per item | `welcome.recheck`, `recheck` `{"items":[…],"more":true}` |
| The platform committed journal-tracked outcomes | mark those journal entries retired | `welcome.journal_ack`, `{"v":2,"type":"journal_ack","seqs":[41,42]}` |
| Storage health | `{"v":2,"type":"health","storage":{…}}` (at most every 5 minutes, and soon when `degraded` changes) | |
| A message was refused | | `{"v":2,"type":"error","code":"…","message":"…","id":"…","retry_after_ms":1000}` |
| The server closes you | | `{"v":2,"type":"close","reason":"revoked"}` (or `rotated`, `replaced`, `rekey`, `server_shutdown` with `reconnect_after_ms`) |
| A new key arrives (only if your hello said `rekey`) | store it in your next slot, then `{"v":2,"type":"rekey_ack","id":"rk_…"}` | `{"v":2,"type":"rekey","id":"rk_…","key":"are_…"}` |

**hello.device.** `{"hardware_id"?, "lib", "features": [...], "boot": 12, "generation": 1, "journal": {"id":
"<8 hex>", "slots": 8}, "outbox": {"ram": 64, "persistent": 16}, "storage": {…}}`. `boot` is the boot counter kept in
flash (+1 at every start; a board without persistence sends a random 31-bit number). `generation` is the one the last
`welcome` gave and the board stored (0 when it has none). `journal` only with a persistent journal; `features` then
holds `journal`, and `outbox` when persistent events can be kept. `storage` is the storage health block (below).

**welcome.** `accepted` and `pending` map each resource key to the command names that are usable or waiting for an
admin's approval; `unavailable` (`{resource: {command: reason}}`) lists commands not usable now, for example
`journal_required` on a board without a journal. `epoch` is the session: keep it and refuse every command whose
`epoch` differs. `generation` is authoritative: store it (with the journal header) and use it in record ids from now
on. `limits` carries `events_per_s` (10), `event_burst` (50), `replay_per_s` (20), `replay_burst` (50) and
`event_window` (8). The platform may send another `welcome` later on the same connection (after an approval):
replace the sets; when its `epoch` differs it is a new session.

**Capability document** (in `hello`), as the platform validates it:

```json
{
  "resources": [
    {
      "key": "relay1",
      "resource_type": "device",
      "name": "Living room switch",
      "commands": {
        "set_relay": {
          "description": "Turn the relay on or off",
          "class": "undoable",
          "delivery": "desired_state",
          "input_schema": { "type": "object", "properties": { "on": { "type": "boolean" } }, "required": ["on"] }
        },
        "dispense": { "class": "final", "delivery": "confirmed", "max_trigger_age_s": 120 }
      },
      "events": {
        "button_pressed": { "payload_schema": { "type": "object" } },
        "door_opened": { "durability": "persistent", "overflow": "drop_newest" },
        "temp": { "max_age_s": 600 },
        "alarm": { "durability": "persistent", "fallback": "ram" }
      },
      "state_schema": { "type": "object", "properties": { "relay": { "type": "boolean" } } },
      "state_history": "ram"
    }
  ]
}
```

Names match `^[a-z][a-z0-9_]{0,62}$`; at most 32 resources, and 32 commands and 32 events per resource; `class` is
`read_only`, `undoable` or `final` (missing means `final`); each schema is a JSON Schema (draft 2020-12) object of at
most 16 KB with only local `$ref`s; no other fields; the whole document at most 128 KB (and the `hello` frame at most
64 KB). Delivery and durability (reliability spec 3.2):

| Field | Where | Values | Default |
|---|---|---|---|
| `delivery` | command | `online_only`, `queue_until_expiry`, `desired_state`, `confirmed` | by class: `read_only` online_only, `undoable` queue_until_expiry, `final` confirmed |
| `max_queue_s` | command | 0-86400; 0 or absent with `online_only` | the preset's |
| `tracking`, `retry` | command | stricter only: `tracking: "journal"`, `retry: "never"` | the preset's |
| `max_trigger_age_s` | command | 1-86400 | none |
| `durability` | event | `ram`, `persistent` | `ram` |
| `fallback` | event | `none`, `ram` (persistent events only) | `none` |
| `overflow` | event | `drop_oldest`, `drop_newest` | `drop_oldest` |
| `max_age_s` | event | 1-604800 (uptime, this boot only) | none |
| `state_history` | resource | `off`, `ram`, `persistent` | `off` |

The platform decides each command's tracking and tells the device per frame: `journal: true` means the command is
journal-tracked. A board without a persistent journal never gets such a frame for a command that needs one (the
platform marks it unavailable unless an admin accepts a weaker guarantee).

### Commands: the receive path

For every `command` frame, in this order (steps 1, 2 and 4-6 are refusals: an `error` frame with the command's `id`,
meaning **definitely not executed**):

1. **Session.** The frame's `epoch` equals the current `welcome`'s, and the frame did not arrive before this
   connection's first `welcome`; else `stale_session`. Admission is serialised with session changes: a close, a
   reconnect or a new `welcome` waits for an admission in progress, and no command is admitted while one runs. A
   handler already running is not cancelled: it finishes, commits its outcome, and its `ack` waits for the next
   `welcome` and goes out on the new connection. Commands that arrived before a drop still run when their epoch is the
   current one (no newer `welcome` came); their answers also wait for the next `welcome`.
2. **Admission deadline.** Time since you received the frame ≥ `ttl_ms` (so `ttl_ms: 0` is always expired):
   `expired`.
3. **Dedupe.** Journal-tracked (`journal: true`): look the id up in the journal. A finished entry (`d`, `f`, `v`)
   answers its stored `ack` with `replayed: true` (`result: null` and `result_truncated: true` when the result was too
   large to keep); an executing entry answers `stage executing`; an interrupted entry answers
   `outcome executing, interrupted: true`. Volatile: the RAM window (the last 32 answers per resource, refusals not
   included) answers the stored `ack` with `replayed: true`. Never run a repeated id again.
4. **Replay protection** (journal-tracked): `seq` ≤ the journal's high-water mark and the id is not in the journal:
   `stale_command`.
5. **Latest-wins** (`order: "latest"`): `seq` lower than the highest executed `seq` of the same resource and command
   (in RAM, and from the journal): `superseded`.
6. **Reservation** (journal-tracked): a reusable slot (`journal_full` when none), two write tokens from the flash
   budget (`journal_busy`), a healthy store (`storage_failed`; also without a persistent journal).
7. **Run.** Unknown resource or command, or `args` not an object: `ack` `failed` with `unknown_resource`,
   `unknown_command` or `invalid_args`. A field of the input schema's `required` list missing from `args`: refused
   `invalid_args` (an `error` frame; not executed). The device checks no other schema rule. Volatile: run the handler
   and `ack`; a result that would put the `ack` over the frame cap is answered with the handler's status,
   `result: null` and `result_truncated: true`. Journal-tracked: send `stage received`,
   commit the journal entry as executing (the **intent**; a failed write refuses `storage_failed`), send
   `stage executing`, run the handler, commit the **outcome**, then `ack` with `recorded: true`. If the outcome write
   fails, `ack` the true status with `recorded: false`; the entry stays executing on flash, so after a reboot it reads
   interrupted (uncertain), never failed.

Ack error codes (`ack.error`): `unknown_resource`, `unknown_command`, `invalid_args` (`args` not an object), `busy`
(more than 16 commands waiting), `failed` (the handler returned false without a message), or the handler's own
message. `result_too_large` is no longer sent: an oversized result is `result_truncated`, journal-tracked or not.
Refusal codes (`error.code`, not executed): `stale_session`, `expired`, `stale_command`, `superseded`, `invalid_args`
(a required field missing), `journal_full`, `journal_busy`, `storage_failed`.

A hello refused for its profile (`error` `unknown_profile`, `profile_mismatch` or `profile_not_allowed`, then a
close) is retried after a random 150-300 s; the client keeps trying (status `InvalidCapabilities` with the code).

### Recheck

`welcome.recheck` and `recheck` frames carry items `{"id","seq","generation","boot","tracking"}` (at most 32 a frame).
Answer **every** item with one `outcome` frame `{"v":2,"type":"outcome","id","seq","status",…}`:

| You find | `status` and fields |
|---|---|
| the item's `generation` is not your current one | `forgotten` |
| a journal entry done, failed or verdict | `done` / `failed` with `result` / `error` (`resolved: true` for a verdict; `recorded: false` if the outcome write failed) |
| a journal entry interrupted | `executing`, `interrupted: true` |
| a journal entry executing (this boot) | `executing` (the `ack` follows) |
| an answer in the RAM window | its `status` and `result` / `error` |
| not found, `tracking: journal`, `seq` > the journal's evicted max | `not_executed` |
| not found, `tracking: volatile`, the item's `boot` is your current boot and `seq` > every command `seq` you saw this boot | `not_executed` |
| anything else | `forgotten` |

### The command journal

A persistent store of journal-tracked commands, 4-64 slots (default 8 in NVS, 16 with a file store, 64 for
`agentruntime connect`). Each entry is a JSON object of at most 256 bytes: `{"id","seq","gen","st","k","r","rt","e",
"vs","em"}`, where `st` is `x` executing, `d` done, `f` failed or `v` verdict (`vs` `d` or `f`); an `x` found at boot
reads as `i`, interrupted. `k` is `<resource>/<command>` (latest-wins and the resolver use it). `r` is the result when
it serializes to at most 192 bytes (else none, with `rt: true`). `em` (evicted max): when an entry overwrites a slot it
stores `max(em, seq)` of the entry it replaces (0 when that one was of another generation). The journal's **evicted
max** is the largest `em`; its **high-water mark** is max(evicted max, the largest `seq` present). Entries of another
generation count as evicted (their slots are free). A header holds the journal id (8 random hex characters, made
when the store is empty) and the generation from the last `welcome`.

- **Reuse order:** an empty slot or one of another generation; else a **retired** finished entry (or a retired
  interrupted one), lowest `seq` first; else an unretired finished entry, lowest `seq` first (counted as
  `evicted_unretired`). Never an executing entry, never an unretired interrupted one; if nothing is left,
  `journal_full`.
- **Retired** is a RAM flag, set by `journal_ack` and `welcome.journal_ack` (both list `seq`s). No flash write.
- **Writes per command:** 2 (intent, outcome), reserved from the flash budget before admission.
- **Resolver:** after a boot, once per interrupted entry, the sketch may say what happened (it reads the hardware):
  done with a result, failed with a code, or "don't know". A verdict is journaled as `v` (one write) and answered with
  `resolved: true`.

### The event outbox

Every event, history state and drop report is an **outbox record** with id `"<generation>.<boot>.<hseq>"`: the
generation (0 before the first `welcome` of a store-less boot or of a new store), the boot counter, and `hseq`, a
per-boot counter from 1 that every record takes (records later dropped keep their number, so a gap is real). Plain
state frames use their own per-boot `sseq` (ordering only). Records stay in the outbox until `event_ack` names them
(stored or refused: both final). An `error` frame naming a record with `rate_limited`, `slow_down`, `unavailable` or
`not_ready` is transient: send it again after `retry_after_ms` (default 1 s). A record with no answer for 30 s while
connected goes again with the same id.

- **Where:** `ram` events in a RAM ring (records and bytes: default 64 / 16 KB, RP2040 32 / 8 KB; a record of up to
  1 KB while offline, larger only while connected); `persistent` events in flash slots (default 16 in NVS, 64 with a
  file store; at most 256 bytes a record), committed before `emit()` returns `persisted`.
- **`emit()` outcomes:** `persisted`, `buffered_volatile` (in RAM; for a persistent event only with `fallback: ram`,
  counted in `fallbacks_total`), `rejected_capacity` (full and `drop_newest`), `rejected_budget` (flash budget spent),
  `rejected_size`, `storage_failed` (the write failed, or no persistent store), `rejected_rate` (connected, the live
  bucket empty and the RAM outbox full), `not_accepted` (undeclared event, or a resource the last `welcome` did not
  accept).
- **Overflow:** `drop_oldest` drops the oldest unsent record of the same event and storage from **this boot** (records
  of earlier boots are never dropped: no report could name them; if there is none the emit is `rejected_capacity`);
  `drop_newest` refuses (`rejected_capacity`).
- **max_age_s:** an unsent record of this boot older than that is dropped (reason `expired`).
- **Drop reports:** dropped records go into a pending `events_dropped` record per (resource, event, reason,
  generation): `ranges` of the dropped `hseq`s (of its own boot), `count`, `reason` (`overflow`, `expired`, `sleep`).
  It stops growing once sent (or at 32 ranges) and is acked like any record. A report that covers persistent events is
  persisted too (when it starts, then at most once a minute while it grows). History states that are dropped are
  counted, not reported.
- **Flash write budget:** a token bucket of 60 writes an hour, burst 20 (NVS), or 1200 an hour, burst 60 (file store),
  shared by journal reservations (2 per command) and persistent records (2: the write and the delete after the ack;
  1 for a drop report rewrite or a verdict).
- **Sending:** after `welcome`, unacked records oldest first by (generation, boot, hseq), records made before this
  connection's `welcome` with `replay: true` at `replay_per_s` (burst `replay_burst`), new ones at `events_per_s`
  (history states: 1 a second per resource), at most `event_window` unacked in flight. `age_ms` (milliseconds since
  `emit`) only for records of this boot; a board with a set clock may send `ts` (Unix ms) instead.
- **Sleep:** `idle()` is true only when nothing is unsent or unacked (or 5 s after `sleep()` was asked for). RAM
  records still unacked when the sleep frame goes are dropped with a `sleep` drop report (sent only if the board
  stays powered); persistent ones survive.

### Generation, boot and storage health

The board stores the generation each `welcome` gives (one header write when it changes). A new or erased store
starts a new journal id with generation 0, so the platform sees a storage reset and assigns a new generation; old
recheck items then answer `forgotten`. The boot counter rises by one at every start and is not renumbered when the
generation changes (this session's state is ordered by the boot in `hello`).

`hello.device.storage` and `health` frames carry:

```json
{"persistent": true, "journal": {"slots": 8, "free": 5, "blocked": 1, "evicted_unretired": 0},
 "outbox": {"ram": [12, 64], "persistent": [3, 16]}, "budget": {"left": 17, "per_hour": 60},
 "oldest_undelivered_s": 3600, "dropped_total": 12, "fallbacks_total": 0, "write_failures": 0,
 "degraded": ["budget_low"]}
```

`blocked` counts executing, unretired interrupted and unrecorded entries. `degraded`: `budget_low` (under 10% of
the burst left), `budget_exhausted` (fewer than 2 writes), `journal_full`, `storage_failed` (a write failed in the
last 60 s, or the store did not open), `outbox_full`. A failed write makes the store unhealthy for 60 s.

### Rules your client must follow

- Only send events and state for resources the last `welcome` accepted, and only events your document declares.
- Follow the receive path above for every command; never run a repeated id again.
- Answer every recheck item with an `outcome`; never stay silent.
- Reconnect after any disconnect with exponential backoff and jitter. After n consecutive failed connections
  (n = 0 after a `welcome`), wait a random time in [cap/2, cap] with cap = min(60 s, 2^(n+1) s): 1–2 s, 2–4 s, 4–8 s,
  8–16 s, 16–32 s, then 30–60 s. Never in a tight loop.
- After `close` `server_shutdown` with `reconnect_after_ms`, wait exactly that long, without counting a backoff step
  and without adding jitter (the hint is already spread). After a 503 with `Retry-After`, wait min(Retry-After, 60 s).
- After `close` with `rotated` or `replaced`, wait at least 30 s (the key is dead, or another connection holds it).
  After `close` with `rekey` (you just acked a new key), reconnect at once with the new key.
  After `close` with `revoked`, stop reconnecting until the key is changed.
- Heartbeat (the device drives it): `hello` may ask for `heartbeat_s` (the server keeps it within 30-240 s) and
  `welcome.heartbeat_s` gives the value H in force (default 120). Send `ping` once H seconds pass with no frame
  received; any frame counts. Drop the connection and reconnect when nothing arrives for H + 30 s, when the handshake
  does not finish in 30 s, or when no `welcome` arrives within 30 s of `hello`. The server never pings; it drops a
  device silent for 2H + 30 s. Over MQTT, MQTT keepalive (30 to 300 s) keeps the connection, so a transport that owns
  keepalive (`ownsKeepalive()`) skips the heartbeat.
- Sleepy devices: the first `welcome` of a connection may carry `queued`, the number of queued commands the server
  sends now. Handle them, wait until every answer and record is out and acked (at most 5 s), then send
  `{"v":2,"type":"sleep","for_s":N}` (1 to 604800) and close the connection.
- Stay under the limits: 64 KB per frame (a build may cap lower, never higher), the record buckets and window above,
  1 plain state update per second per resource (the library sends the latest), JSON nested at most 32 deep.
- Apply a `desired` state, then report your state; ignore one for a resource you do not have.
- Make physical commands idempotent where you can (set on or off, not toggle), and give one-shot actions the
  `confirmed` preset so the journal tracks them.

**MQTT.** The same frames as JSON payloads on `edge/v1/{endpoint_id}/up` (device to cloud) and `/down`, QoS 1, clean
sessions. A PUBACK means only that the broker took the frame: `event_ack` and the journal are the guarantees.

### Provisioning (optional)

A device flashed with a provisioning key (`arp_…`, one key for a whole batch) gets its own endpoint key once, over
HTTPS on the same host and CA, before it opens the WebSocket:

```
POST /v1/edge/provision
Authorization: Bearer arp_<key id>_<64 hex>
Content-Type: application/json

{"hardware_id": "AA:BB:CC:DD:EE:01", "fw": "pump-1.0", "lib": "my-port/0.1"}
```

`hardware_id` is 1-64 characters `[A-Za-z0-9:_-]`, stable for the board (a factory MAC or serial), not a secret.
`201` (new endpoint) or `200` (a new key for an endpoint that never connected, or after an admin allowed
re-provisioning) answers `{"endpoint_id","key":"are_…","status":"active"|"pending","name"}`. Store the key so it
survives a power cut **before** using it, then connect with it; never send the provisioning key again from that board.
Refusals: `400 invalid_hardware_id`, `401 invalid_provisioning_key` (unknown, revoked or expired, one answer),
`403 hardware_not_allowed`, `403 quota_exhausted`, `409 already_provisioned`: retry after minutes, not seconds;
`429 rate_limited` (wait at least 60 s) and `503`: back off as for a connect. With `status` `pending`, the connect is
refused until an admin approves the board (the connect answers `403` with body `enrollment_pending`); keep retrying
with backoff.

### Device block and key rotation (optional)

`hello.device` (an object of at most 8 KB; feature names `[a-z][a-z0-9_]*`) may hold `"features": ["rekey"]`. Announce `rekey` only if you can store a new key so that it survives a power
cut, in a second slot. Then:

- On `rekey`: write the key to your **next** slot and commit, then send `rekey_ack` with the frame's `id`. If you
  cannot store it, send nothing (the old key keeps working; the platform tries again later).
- On `close` `rekey`: reconnect at once with the next key.
- At boot: try the next slot first; on `401` erase it and use the current slot at once.
- After a `welcome` on a connection made with the next key: store it as current, then erase the next slot.

The platform accepts both keys until the new one has been used once, then refuses the old one.

### Over-the-air updates (optional)

Announce `ota` in `device.features` and `device.ota: {target, product, key_ids, security_version, slot_bytes}` only
if the board has a second app slot and can switch back to the first by itself. `key_ids` are the trusted signing keys
(at most 2): `k_` + the first 16 hex characters of SHA-256 of the key's DER SubjectPublicKeyInfo.
`security_version` is the highest confirmed one (kept across power cuts). Then:

- `ota` `{id, url, manifest, sig, ttl_ms}`: check, before downloading anything and in this order, that the manifest's
  `key_id` is trusted (`untrusted_key`), that `sig` (base64 DER ECDSA P-256 over SHA-256 of the exact `manifest`
  bytes) verifies (`bad_signature`), that the manifest is valid and byte-for-byte canonical (`invalid_manifest`;
  rules in the platform contract, section 13.2), then `product` (`wrong_product`), `target` (`wrong_target`),
  `security_version` ≥ the stored one (`security_version_too_low`), `size` ≤ the slot (`too_large`). A refusal is
  `{"type":"ota_status","id","status":"failed","error":"<code>"}`. `test/vectors/ota_vectors.json` (sections
  `canonical`, `verify`, `device`) holds the cases every implementation must agree on.
- To postpone, send `deferred` with `retry_after_s`. Otherwise send `accepted`, download `GET <url>` from the router
  with `Authorization: Bearer <endpoint key>` (resume with `Range: bytes=<n>-`, answered `206`; `403 no_live_offer`
  means the offer is gone), write into the other slot while computing SHA-256, and report `downloading` with `pct` at
  every 10%. Then `verifying` (hash: `hash_mismatch`), `installing` (write and switch the boot slot: `write_failed`),
  `rebooting`, restart. Before switching, store the target id and the old slot so they survive a power cut.
  `ota_cancel` with the running id: stop and send `failed` `cancelled`. Other errors: `download_failed`,
  `low_memory`.
- After the restart: send `"ota": {"id", "result": "booted"}` in `hello` and the manifest's `version` as `fw`; after
  the first `welcome`, confirm the image, store its `security_version` and send `ota_status` `confirmed`. Without a
  `welcome` within 3 boots or 10 minutes, boot the old slot and, from it, report `"result": "rolled_back"` in `hello`
  (and `ota_status` `rolled_back` after the welcome).

This library implements the checks and the flow once (`EdgeOtaManifest.*`, `EdgeOta.*`, host-tested); a board supplies
an `EdgeOtaPlatform` (slots, boot partition, persistent store, HTTPS download, restart) and calls
`EdgeClient::enableOta(product, publicKeyPem, securityVersion, platform)`.

### Over-the-air updates on ESP32: what the core does (checked 2026-12-11)

- **Arduino-ESP32 4.0.0** (ESP-IDF 6.1.1; `tools/esp32-libs/4.0.0/sdkconfig`): `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`,
  `CONFIG_APP_ROLLBACK_ENABLE=y`, `CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK` not set. So the precompiled bootloader has app
  rollback on: a new image boots as `PENDING_VERIFY`, and if the board resets before the app is marked valid the
  bootloader marks it aborted and boots the previous slot. But `initArduino()` (`cores/esp32/esp32-hal-misc.c`) calls
  `verifyRollbackLater()` (weak, returns false) before `setup()` and, for a `PENDING_VERIFY` image, `verifyOta()` (weak,
  true) and then `esp_ota_mark_app_valid_cancel_rollback()`: by default every new image is confirmed before the sketch
  runs, which would make the bootloader's rollback useless.
- **What the library does:** `EdgeEsp32Ota.cpp` defines `verifyRollbackLater()`. It returns true only on the first boot
  after the library itself installed an image (a marker in RTC memory set just before `esp_restart()`), so that image
  stays `PENDING_VERIFY` until the first `welcome`, when the library calls `esp_ota_mark_app_valid_cancel_rollback()`.
  A crash, watchdog or power cut before that makes the bootloader go back to the old image; the old image finds the
  update record in NVS and reports `rolled_back`. Images installed another way (ArduinoOTA, HTTPUpdate) are confirmed
  at startup as before. The library's own boot counter (3 boots) and 10-minute timer apply as well; they matter when
  the bootloader has no app rollback (custom builds), and the 10-minute timer covers an image that runs but never
  reaches the platform (it calls `esp_ota_mark_app_invalid_rollback_and_reboot()`, or sets the old boot partition).
  With the core's bootloader, then, "3 boots" is effectively "the first reset". A sketch that defines its own
  `verifyRollbackLater()` builds with `-DEDGE_OTA_NO_ROLLBACK_HOOK` and calls `edgeOtaDeferValidation()` from it.
- **Arduino-ESP32 3.x:** the same `initArduino()` code and, as far as we know, the same rollback setting in its
  precompiled bootloader; not checked on this machine (only core 4.0.0 is installed), so check
  `tools/esp32-libs/<version>/sdkconfig` before relying on it.
- **mbedTLS:** core 4.0 ships mbedTLS 4.1.1 (TF-PSA-Crypto), where the old `sha256.h`/`ecdsa.h` APIs are private.
  The library uses only `mbedtls_pk_parse_public_key`, `mbedtls_pk_write_pubkey_der`, `mbedtls_pk_verify` and
  `mbedtls_md` (SHA-256), which mbedTLS 3.6 (core 3.x, host tests) and 4.x both keep, and calls `psa_crypto_init()`
  on 4.x.
- **Memory:** the download opens a second TLS connection while the WebSocket stays up. The 60 KB free-heap floor for
  `low_memory` is an estimate (two mbedTLS sessions with 16 KB record buffers each, plus HTTP buffers); measure free
  heap during a download on a real board and raise the floor, or close the socket during the download, if it is
  tight. Not measured yet: no board was available when this was built.

### The compact binary codec

The same protocol also has a compact binary encoding, which the Lite build (`AgentRuntimeEdgeLite.h`,
`src/edge/lite/`) speaks. The meaning of every message is the same as above; only the bytes differ. The server picks
the codec from the first frame: a binary frame whose first byte is `0x01` (hello) means compact for the whole
connection, and a text frame means JSON.

- **Frame:** `op` (1 byte), `len` (2 bytes, big-endian), then `len` bytes of body, sent as one WebSocket binary frame.
  Only MCP frames (`0x40`, `0x41`) may use the extended length (`len` = `0xFFFF`, then 4 bytes).
- **Opcodes:** hello `0x01`, welcome `0x02`, ping `0x03`, pong `0x04`, close `0x05`, error `0x06`, sleep `0x07`,
  health `0x08`, command `0x10`, ack `0x11`, stage `0x12`, outcome `0x13`, recheck `0x14`, journal_ack `0x15`,
  event `0x20`, event_ack `0x21`, events_dropped `0x22`, state `0x23`, desired `0x24`, rekey `0x30`/`0x31`, OTA
  `0x38`-`0x3A`, MCP `0x40`/`0x41`.
- **Numbers instead of names:** resources are indexes, and commands, events and fields are numbers (1-255). They come
  from a published profile (hello carries its number, version and an 8-byte hash) or, in dynamic mode, from the
  order of the capability document the device sends in hello.
- **Commands** carry `seq` and an 8-byte command key (the first 8 bytes of SHA-256 of the command id) instead of the
  id. Dedupe, the answer window and the journal key on the command key; acks and outcomes name the `seq`.
- **Values:** with a profile, a value whose fields are all fixed-width (or strings up to 255 bytes) is positional
  (a presence bitmap for optional fields, then the fields in number order); any other value is a CBOR map keyed by
  field number. In dynamic mode values are CBOR maps with text keys.
- **`max_rx`** in hello says the largest frame the device can receive; the server cuts recheck and journal_ack lists
  to fit.

- **Framing errors close the connection.** A frame whose `len` does not match the message, an extended length on a
  frame other than MCP, or a text frame on a compact session: send `error invalid_frame`, close, and reconnect with
  the backoff. A frame larger than the `max_rx` the device announced is refused `frame_too_large` and the connection
  stays.
- **Receive checks** are the same as in JSON, in the same order: another epoch `stale_session`; `ttl_ms` 0 `expired`
  (expired when the time since receipt ≥ `ttl_ms`); then dedupe by `ck`. A profile command missing a required field
  is refused `invalid_args` and not run. A result that does not fit the device's buffer or a frame is answered with
  `result_truncated` and no result. Recheck items of another generation answer `forgotten` before anything else.

`test/vectors/compact_frames.json` holds byte-exact frames for each opcode. They are the same vectors the server's
codec is tested with, and `test/host/test_lite.cpp` checks the Lite build against them.

## 4. Conformance checklist

A client is compatible when it passes all of these against the conformance server:

1. Connects with the key in the header and is refused with a bad key, without a fast retry loop.
2. Sends `hello` with a capability document that passes the platform's validation, and `device.boot` and
   `device.generation`.
3. Pings the server when it has received nothing for the heartbeat `H` (`welcome.heartbeat_s`), and stays connected
   for an hour. The server never pings; it answers each `ping` with `pong` at once.
4. Runs a command and answers `ack` within its `ttl_ms`; answers a repeated `id` with the stored answer and
   `replayed: true`, without running it again; refuses an expired command (`error` `expired`) and a command of another
   session epoch (`error` `stale_session`).
5. Sends events with unique record ids `"<generation>.<boot>.<hseq>"` and keeps them until `event_ack`.
6. Sends state that passes its `state_schema`, with `sseq`.
7. Reconnects with backoff and jitter after the server drops it, and stops after `close` `revoked`.
8. Stays within every limit under a burst test.
9. Applies a `desired` state and reports a state carrying it within 10 seconds (skipped when no resource declares a
   state schema with properties).
10. After a reconnect, answers every `welcome.recheck` item with an `outcome`: the command it remembers with its first
    answer, an id it never saw (a `seq` above every one it saw this boot) `not_executed`, an item of another
    generation `forgotten`.

**Running it.** `cd conformance && go run .` (add `-quick` for a short desk run, `-addr 0.0.0.0:8787` to reach it
from a board). It prints the URL and test key. By default every check group runs twice, once per codec (see
"Codecs and passes" below). Then, in each pass:

- refuses the first two connection attempts with 401 and measures the retry gaps (check 1);
- validates `hello` with the platform's rules and answers `welcome` with an epoch, generation 1 and the limits,
  accepting every resource (check 2);
- applies a heartbeat in every `welcome` (`heartbeat_s`: the hello's `heartbeat_s` within 30-240 s, default 120;
  `-quick` and `-heartbeat N` apply N seconds, 5 with `-quick`), stays quiet for the soak (an hour by default) and
  checks that the client pings after each `H` without a frame (not much earlier, and never a silence much longer
  than `H` without one); it drops a WebSocket that sends nothing for 2H + 30 s (check 3);
- sends the first declared command with arguments built from its schema (`-command`, `-args` to choose), repeats its
  id, then sends one with `ttl_ms: 0` and one with another epoch (check 4);
- waits for an event, a state report and a burst of at least 50 events in one second, acking every record and
  checking ids, schemas, rates (live 10/s burst 50, replay 20/s burst 50) on every frame (checks 5, 6, 8);
- drops the connection, refuses two attempts with 503, measures the gaps and looks for jitter, accepts with a recheck
  list, then sends `close` `revoked` and watches that the client stays away (checks 7, 10).

**MQTT.** `go run . -quick -mqtt` serves the checklist over MQTT over WebSocket at `/v1/edge/mqtt` (client id = the
endpoint id, password = the key, topics `edge/v1/<endpoint id>/up` and `/down`, QoS 1, clean sessions). Check 3 becomes
"stays connected through keepalive for the soak". Any other topic, a wildcard subscription or a retained publish gets
the client dropped, as the router does with MQTT 3.1.1 clients. Check 11 (both modes, optional): a sleep frame with
a valid `for_s`, then the client hangs up within 5 s.

**Over-the-air updates.** `go run . -quick -ota` runs five extra checks (O1-O5) instead: the `ota` block in `hello`,
refusing an image with a bad signature, a signed update's status sequence with a download cut off halfway (the client
must resume with `Range`), and after the restart `hello` with `ota {id, result: booted}` plus `confirmed`. The client
must trust the published test key "a" of `test/vectors/ota_vectors.json`. These run once, in the codec the client
picks (with an explicit `-codec json` or `-codec compact`, in that one).

### Codecs and passes

The server speaks both codecs of the compact protocol spec: JSON v2 and the compact binary codec. The first frame of
a connection picks it: a text frame is JSON, a binary frame starting with `0x01` (a compact hello) is compact. From
then on every frame both ways uses that codec. The server decodes compact frames to JSON and encodes its answers
through the relay's own codec package (agentruntime-mcp-go `relay/edgecodec`), so every check runs unchanged in both.

`-codec json|compact|both` (default `both`) chooses the passes. With `both`, the base checklist, `-reliability`
(RC1-RC10) and `-compact` (C1-C11) each run twice against the same client, started again for each pass. A pass fails
check 2 (or the reliability H check) when the client's hello is in the other codec.

**Starting the client.** With `-client "<command line>"` the server starts the client itself, adding the pass's
flags, and starts it again whenever it exits with a code other than 0 (the reliability client exits on purpose at
fault points; that is how a board boots). The command line is split on spaces (no quoting). Its output goes to
`-client-log FILE`. Without `-client`, the server prints the flags to add and waits for you to start the client.
`scripts/run-conformance.sh` passes `-client` for the host build (`CODEC=json` or `CODEC=compact` for one pass,
`COMPACT=1` for C1-C11). The host client is one binary with both builds: `--codec json` (the default) runs the test
device on the full build, `--codec compact` the same device on the Lite build (`test/host/host_lite.cpp`, profile 901
from `test/host/profile_901.h`). Lite has no journal, so it has no reliability device: `RELIABILITY=1` runs JSON only
unless `CODEC` is set, and C8 does not apply to Lite.

**Client flags.** A conformance client accepts these (unknown flags must not stop it). The server adds them:

| Flag | When | The client |
|---|---|---|
| `--codec json\|compact` | every pass of `-codec both` or `-codec compact` (not with an explicit `-codec json`, so a client without the flag still runs that pass) | speaks that codec |
| `--reliability --store DIR` | `-reliability` passes and C8 | is the reliability test device below, its store in `DIR` (a fresh directory per pass) |
| `--compact-checks` | C1, C3, C6, C7, C9-C11 | adds resource `types` to the base test device (below) |
| `--profile N` | C3-C6, C9-C11 | sends `"profile": {"number": N, "version": 1, "hash": <the pinned hash of N>}` instead of `capabilities` |
| `--profile-hash HEX` | C4 | sends this hash instead of the pinned one |
| `--max-rx N` | C10 | says `max_rx: N` in `hello` |

**Heartbeat (compact protocol spec 5).** The server sends no pings on any codec. The client asks for a heartbeat in
`hello.heartbeat_s` (0 = the default); `welcome.heartbeat_s` is the one applied. The client pings when it has
received nothing for `H`, and drops the connection and reconnects when nothing arrives for `H + 30 s`. The server
answers every `ping` with `pong` (JSON: echoing `id`) and drops a WebSocket silent for `2H + 30 s`. Over MQTT the
transport's keepalive does this job: no ping frames.

**max_rx.** `hello.max_rx` is the largest frame body the client accepts (compact: after the 3-byte header; JSON: the
text). The server splits `welcome`, `recheck` and `journal_ack` to fit it: the welcome keeps as many recheck items
and journal acks as fit, `recheck` frames (`more: true` but on the last) and `journal_ack` frames carry the rest,
and never more than 32 recheck items a frame. Nothing is dropped.

### Codec checks (`-compact`, C1-C11)

`go run . -compact -quick` (WebSocket only) runs the checks of the compact protocol spec, section 12, once per codec
where they apply. The client is started once per phase with the flags of that phase:

| Phase | Client flags | Checks |
|---|---|---|
| profile | `--compact-checks --profile 901 --max-rx 1024` | C1, C3, C6, C11, C10, C9, then C2 (compact) |
| dynamic | `--compact-checks` | C7 (compact only) |
| mismatch | `--profile 901 --profile-hash 0000000000000000` | C4 |
| unknown | `--profile 999` | C5 |
| records | `--reliability --store DIR` | C8 |

**Test profiles.** The server knows two profiles, numbered in the platform range, as wire tables in
`conformance/profile_901.json` (the base test device and resource `types`) and `conformance/profile_902.json` (the
reliability device `rel`). It accepts only these numbers, version 1, with these hashes, and refuses anything else as
control does (`unknown_profile`, `profile_mismatch`, each followed by a close):

| Profile | Hash (`hello.profile.hash`) |
|---|---|
| 901 | `f57b1e6e36914ee9` |
| 902 | `c9d48d72082ddb82` |

The hashes are not control's wire hash (SHA-256 of the RFC 8785 projection, spec 2.4). For conformance they are only
stable values: the first 8 bytes of SHA-256 of the table file with LF line endings. Generate the client's profile
constants (resource indexes, command and event ids, field numbers, enum indexes) from those files.

**The `types` resource** (`--compact-checks`), declared after `relay1`, its commands in this order:

| Command | Args | Answers |
|---|---|---|
| `echo` | every field type of profile 901: `b` bool (required), `i` int, `i8`…`i64`, `u` uint, `u8`…`u64`, `f` float, `f32`, `f64`, `s` string, `by` bytes, `e` enum (off, auto, on), `arr` array of int16, `obj` object {`x` int32, `label` string}, `any` | its args as the result; a missing `b` is refused with `error invalid_args` (not executed) |
| `mixed` | none | `{"n": 1}` plus any undeclared field, for example `"note": "mixed"` (a name key next to field numbers) |
| `big` | `bytes` uint32 (required) | a result `{"data": "<bytes characters>"}`; larger than the client's frame cap, so the client answers `result_truncated: true` and no result |

In dynamic mode the document declares the same commands with JSON Schemas (`echo` requires `b`).

| # | Check | Pass when |
|---|---|---|
| C1 | Codec choice | the first frame is a hello in the pass's codec and the server sent nothing before it; a command sent in the other codec mid-session is not executed (closing the connection is what the relay does; refusing or ignoring the frame also passes, and the note says which) |
| C2 | Bad frames (compact) | a frame whose length does not match, and an `event_ack` with the extended length (MCP frames only), each make the client close the connection; an `error invalid_frame` first is recommended |
| C3 | Profile hello | profile 901 is accepted; `set_relay` (fixed args) answers `{"relay": true}`; the button event and the state after the welcome decode in the profile's numbering |
| C4 | Profile mismatch | the server answers `error profile_mismatch` and closes; the client does not come back for 150 s (`-quick`: `-revoke-wait`, 15 s): profile refusals are retried after 2.5-5 minutes |
| C5 | Unknown profile | `error unknown_profile` and a close; the same wait |
| C6 | Typed args | `echo` returns all 20 fields equal (integers exactly); compact results use field numbers; `echo` without `b` is refused `invalid_args` |
| C7 | Dynamic mode (compact) | the document's order numbers the commands (`echo` 1, `mixed` 2, `big` 3: command 2 runs `mixed`); the echo result and the event payload are CBOR maps with text keys |
| C8 | Record ids | live records carry no `full_id` and a known time, and three consecutive ones are acked by one `event_ack` range; a refused record is dropped, not sent again; after a restart, unacked persistent records come back with `full_id` and the time unknown (or `ts`), never `age_ms` |
| C9 | Heartbeat | with `heartbeat_s: 30` in the welcome and the server silent, the client pings after 30 s; the pong is sent; the next ping is left unanswered, and the client drops the connection 30 s later (H + 30 s after the pong) and reconnects |
| C10 | max_rx | the welcome after a reconnect lists 40 recheck items; they arrive split (no frame over 1024 bytes, at most 32 items a frame) and the client answers all 40 `not_executed` |
| C11 | Results | `mixed` is accepted with declared and undeclared keys (compact: field numbers and names in one map); `big` 70000 bytes answers `result_truncated: true` without a result |

Where the server differs from the router today (agentruntime-mcp-go 79c0277): the router answers a text frame on a
compact session, and an undecodable compact frame other than the hello, with `invalid_frame` but keeps the
connection; and it answers a profile refusal without closing at once (the device closes, or the hello wait ends the
connection). The conformance server follows the spec: it closes.

### Reliability checks (`-reliability`, RC1-RC10)

`go run . -reliability -quick` (add `-mqtt` for MQTT) runs the reliability checks of the Edge reliability spec
(section 12.3) instead of the checklist. The server plays the platform: it gives every session an epoch, keeps the
authoritative generation (and raises it when it sees a storage reset), numbers commands with a per-endpoint `seq`,
lists unresolved commands in `welcome.recheck`, retires journal entries with `journal_ack`, and acks records at once,
holds them, or delays them 300 ms (to see the window). Every port runs these checks; edge-micropython ports them
against this server, so this server is the reference.

The client under test is a **test device** with a persistent store that survives a restart, restarted by a runner
whenever it exits (with `-client` the server does this, adding `--reliability --store DIR` with a fresh directory per
pass; `scripts/run-conformance.sh` with `RELIABILITY=1` runs it for the host build, `test/host/host_client.cpp`). In
profile mode it may send profile 902 instead of its document. It declares resource `rel`:

| Command | Class, delivery | Does |
|---|---|---|
| `pulse` | final, confirmed (sent journal-tracked) | counts one execution in its test state, which survives a restart (records "began" and "did" per id for the resolver) |
| `count` | read_only | answers `{pulse, slow, level}` execution counts |
| `slow {ms}` | undoable | sleeps `ms`, then counts |
| `level {level}` | undoable, desired_state | counts (latest-wins tests use `order: "latest"`) |
| `emit_test {event, n, bytes, pump}` | undoable | emits `n` events (a payload padded to `bytes`), counting `emit()` outcomes by name; `pump` calls `loop()` between them |
| `status` | read_only | answers the storage block, `boot`, `generation`, `outbox_ram`, `outbox_persistent`, `budget_left`, `journal_id` |
| `store_fault {fail}` | undoable | makes every store write fail, or not |
| `gen {tick_ms, door_ms}` | undoable | emits `tick` and `door` at those intervals (0: off), online or not |
| `restart` | undoable | exits after the ack (the runner starts it again: the next boot) |
| `factory_reset` | final | wipes the store after the ack and exits |
| `resolver {mode}` | undoable | `counter`: from the next boot, resolve interrupted entries from the test state (did: done; began: failed `partial`; else failed `not_started`); `off` |

Events: `tick` (ram), `note` (ram, drop_newest), `door` (persistent), `alarm` (persistent, fallback ram, drop_newest).
Capacities: journal 4 slots, RAM outbox 32 records, persistent outbox 16 slots, a file store (flash write budget
1200 an hour, burst 60). Faults: a command's `args` may carry `"fault": "<point>:<crash|drop>"`; at that boundary of a
journal-tracked command (3 frame received, 4 intent committed, 5 the action starts, 6 the action completed,
7 outcome committed) the client ends its process (`crash`, exit 137) or drops the connection (`drop`). The host
build also takes `EDGE_TEST_FAULT=<point>:<kind>` for the first journal-tracked command of the process.

| # | Check | Pass when |
|---|---|---|
| RC1 | Failure boundaries 3-7, crash and drop | after the restart or reconnect, the recheck outcome and the execution count are: 3 crash `not_executed`, 0; 3 drop `done`, 1; 4 crash `interrupted`, 0; 5 crash `interrupted`, 0; 6 crash `interrupted`, 1; 7 crash `done`, 1; 4-7 drop `done`, 1; never 2. With the resolver: 4 crash `failed` `resolved`, 6 crash `done` `resolved` |
| RC2 | Outage (`-outage`, default 60 min, `-quick` 2 min) | `tick` every 250 ms and `door` every 4 s while connects are refused: replayed records arrive oldest first, within the replay rate and the window of 8; every `hseq` of the boot from 1 to the highest arrives exactly once, as a record, a drop report or inside a drop report's ranges; `tick` overflow is reported; the outbox is empty after the acks |
| RC3 | Restart with undelivered records | unacked `door` records come back after a restart with the same ids and `replay: true`, the boot is greater, unacked `tick` records are gone with no drop report, nothing acked is sent again |
| RC4 | Duplicate commands | a repeated id on the same connection, after a reconnect and after a restart (journal) answers `replayed: true`; each command ran once |
| RC5 | Duplicate events | unacked for 30 s: sent again with the same ids; repeated and unknown `event_ack`s change nothing |
| RC6 | Epoch | after a second `welcome` with a higher epoch on the same socket, commands with the old epoch are refused `stale_session` and do not run; a handler running when the connection dropped acks on the next connection |
| RC7 | Deadlines | `ttl_ms: 0` is refused `expired` (journal-tracked and volatile); nothing runs |
| RC8 | Overflow and outcomes | `note` 40 into 32: 32 `buffered_volatile`, 8 `rejected_capacity`; `tick` 40: 40 `buffered_volatile` and an acked drop report of 8; `door` over 256 bytes `rejected_size`, `alarm` the same size `buffered_volatile`; an undeclared event `not_accepted`; spending the budget: `persisted` then `rejected_budget`, degraded `budget_exhausted`, `alarm` `buffered_volatile` with `fallbacks_total` counted; `tick` 300 pumped faster than 10/s: `rejected_rate`; a failing store: `door` `storage_failed`, `alarm` `buffered_volatile`, `pulse` refused `storage_failed` and not run, degraded `storage_failed` |
| RC9 | Drain close | after `close` `server_shutdown` with `reconnect_after_ms: 3000` the client comes back after 3-5 s; a refused attempt then is retried after 1-2 s (no backoff step was counted); unacked records are replayed; a 503 with `Retry-After: 4` makes it wait 4-6 s (WebSocket only) |
| RC10 | Journal | every slot an unretired interrupted entry: `journal_full` and `blocked` = slots; `journal_ack` retires them and the next command runs; more unretired commands than slots: `evicted_unretired` ≥ 1; a duplicate of an evicted command `stale_command`; an older `seq` with `order: "latest"` `superseded`; after a factory reset: a new journal id, generation 0 in `hello`, the platform's next generation, old items `forgotten`, new records in the new generation with boot 1 |
| H | hello | every `hello` carries `boot`, `generation`, `journal {id, slots}`, `outbox`, the storage block and the `journal` and `outbox` features; the boot rises across restarts and stays across reconnects; the stored generation is the welcome's |

What it cannot see: whether a repeated command really did not run again on a device whose test client does not
count executions (the reliability client does), and whether the platform would start a second workflow for a
duplicate record (it reports resends it acked again).

## 5. Behaviour constants

Both libraries (edge-arduino and edge-micropython) and `agentruntime connect` keep these values (Phase 4 D24). A
port must keep them too; capacities may only be changed through the documented settings, and a frame cap may only be
lowered. "C++" names the constant in `src/edge/EdgeClient.h` (`EdgeProtocol::`).

| What | Value | C++ |
|---|---|---|
| Frame version | 2 | `kProtocolVersion` |
| Frame size | 64 KB (RP2040 builds and MicroPython 16 KB, ESP8266 builds 8 KB by default; may only be lowered) | `kMaxFrameBytes` |
| Capability document / each schema | 128 KB / 16 KB | `kMaxDocumentBytes`, `kMaxSchemaBytes` |
| Resources / commands and events per resource | 32 / 32 | `kMaxResources`, `kMaxCommands`, `kMaxEvents` |
| JSON nesting | 32 | `kJsonNestingLimit` |
| Reconnect backoff after n failures | random in [cap/2, cap], cap = min(60 s, 2^(n+1) s), at least 1 s | `backoffDelayMs` |
| Close `rotated` / `replaced` | at least 30 s (backoff step 5) | |
| Close `server_shutdown` with `reconnect_after_ms` | exactly that long, no backoff step, no jitter (capped at 5 min) | |
| 503 with `Retry-After` | min(Retry-After, 60 s) | `kRetryAfterMaxMs` |
| Heartbeat `H` (WebSocket) | asked in `hello.heartbeat_s` (0 = the default), applied in `welcome.heartbeat_s`: default 120 s, within 30-240 s | `_heartbeatMs` |
| Device ping | after `H` with no frame received; the server never pings and answers `pong` at once | |
| No frame from the server (WebSocket) / handshake / welcome | `H` + 30 s (a ping unanswered for 30 s) / 30 s / 30 s | `kHeartbeatSlackMs`, `kConnectTimeoutMs` |
| The server drops a silent WebSocket | after 2`H` + 30 s without a frame | |
| `max_rx` (largest frame body the device accepts, in `hello`) | ESP8266 1,024 B; RP2040 4,096 B; ESP32 8,192 B; MicroPython 4,096 B; `agentruntime connect` 65,535 B. The server splits `welcome`, `recheck` and `journal_ack` to fit it | |
| Compact frame | 3-byte header (opcode, u16 length; extended u32 length for MCP frames only), at most 65,535 B of body; one frame per WebSocket binary message or MQTT payload | |
| Profile refusal (`unknown_profile`, `profile_mismatch`, `profile_not_allowed`) | retried after 2.5-5 minutes | |
| Commands waiting to run | 16 (more: `busy`, or `journal_busy` when journal-tracked) | `kMaxQueuedCommands` |
| Volatile answers remembered | 32 per resource | `kDedupWindow` |
| Acks and outcomes waiting for the next welcome | 16 (oldest dropped; the platform rechecks) | `kMaxPendingAnswers` |
| `ttl_ms` rule | expired when the time since receipt ≥ `ttl_ms` | |
| Live records | 10/s, burst 50 (`welcome.limits`) | `kEventRatePerSecond`, `kEventBurst` |
| Replayed records | 20/s, burst 50 | `kReplayRatePerSecond`, `kReplayBurst` |
| Unacked records in flight | 8 | `kEventWindow` |
| Unanswered record sent again after | 30 s | `kRecordResendMs` |
| Transient record refusal without `retry_after_ms` | 1 s | |
| Plain state | at most 1/s per resource, latest wins, again after every welcome | `kStateIntervalMs` |
| Journal slots | 4-64; default 8 (NVS), 16 (file store; 8 on ESP8266), 64 (`agentruntime connect`) | `kJournalMinSlots`, `kJournalMaxSlots`, `kJournalSlotsNvs`, `kJournalSlotsFile`, `kJournalSlotsFileSmall` |
| Journal entry / kept result | 256 bytes / 192 bytes | `kJournalEntryBytes`, `kJournalResultBytes` |
| RAM outbox | ESP32 64 records / 16 KB; RP2040 and MicroPython 32 / 8 KB; ESP8266 16 / 4 KB | `setOutboxCapacity()` |
| Largest RAM record offline / persistent record | 1 KB / 256 bytes | `kMaxRamRecordBytes`, `kMaxPersistentRecordBytes` |
| Persistent outbox slots | 16 (NVS), 64 (file store; 16 on ESP8266) | `kOutboxSlotsNvs`, `kOutboxSlotsFile`, `kOutboxSlotsFileSmall` |
| Drop report | at most 32 ranges; persisted at most once a minute while it grows | `kMaxDropRanges`, `kDropPersistIntervalMs` |
| Flash write budget | 60/h burst 20 (NVS); 1200/h burst 60 (file store) | `kBudgetPerHourNvs`, `kBudgetBurstNvs`, `kBudgetPerHourFile`, `kBudgetBurstFile` |
| Writes: journal-tracked command / persistent record / drop report / verdict | 2 / 2 / 2, then 1 per rewrite / 1 | |
| Store unhealthy after a failed write | 60 s | `kStorageRetryMs` |
| Health frame | at most every 5 minutes; soon (10 s) when `degraded` changes | `kHealthIntervalMs` |
| `budget_low` | under 10% of the burst left | |
| `sleep()` waits for unsent records and answers | 5 s | `kSleepFlushMs` |
| Longest sleep | 7 days | `kMaxSleepSeconds` |
| Boot without persistence | a random 31-bit number | |
| Journal id | 8 random lower-case hex characters, made when the store is empty | |

## 6. Where builders get help

- This repository: examples, adapters, this guide, issues.
- New adapters and ports are welcome as pull requests, with the board added to the README and the conformance
  results attached.

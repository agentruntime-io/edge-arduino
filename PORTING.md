# Porting AgentRuntime Edge: adapters, ports and clients from scratch

The CPU type does not matter. A device connects with an outbound WebSocket over TLS and speaks small JSON messages.
Any device with a network connection, a TLS client, a WebSocket client that can send an `Authorization` header, and
enough memory can be an Edge device.

| Path | For | Effort |
|---|---|---|
| **Use the library** | A board the library already supports (ESP32, Raspberry Pi Pico W, Pico 2 W) | Add the library, write your commands and events |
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

**Clock.** Command timeouts use relative milliseconds. With the default Arduino-ESP32 core, TLS does not check
certificate dates, so an ESP32 needs no synced clock; production firmware may turn on date checks, and then it needs
NTP before connecting. BearSSL (the Arduino-Pico core's TLS) checks them, so the Pico adapter sets the clock with NTP
before its first TLS connect (10 s cap) and falls back to the firmware's build time.

## 2. The library and its adapter boundary

| Part | Files | What it does | Board-specific? |
|---|---|---|---|
| **Protocol core** | `src/edge/EdgeClient.h/.cpp` | Builds and checks the capability document, runs `hello`/`welcome`, answers `ping`, dispatches `command` frames to handlers, remembers the last 32 command ids per resource, enforces `ttl_ms`, sends `event` and `state` within the limits, reconnects with backoff and jitter | No (C++17, ArduinoJson 7) |
| **Transport adapter** | `src/edge/EdgeTransport.h` (interface), `src/edge/EdgeEsp32Transport.*`, `src/edge/EdgePicoTransport.*`, `src/edge/EdgeEsp32MqttTransport.*` (MQTT) | Opens the TLS WebSocket with the header (or the MQTT connection with the key as password), sends and receives text frames, reports connect and disconnect, gives the time in milliseconds and random numbers | Yes, one per network stack |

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
};
```

Rules for adapters:
- `authorizationHeader` is the whole header value (`Bearer are_…`): send it as `Authorization: <value>` without
  adding a prefix. Many WebSocket libraries only offer Basic auth; check that yours can send a raw value or an extra
  header.
- Report a refused handshake through the disconnect handler with its HTTP status (401 wrong or revoked key, 503 the
  platform could not check it), so the core can report it. Use 0 when there is no status.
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

## 3. The protocol (version 1)

Implement it exactly; the server does not adapt to clients. When porting the library, keep the protocol core's
behaviour identical: the same backoff, dedup window, timeouts, limits and message shapes. Port the core first, then
the transport.

**Connect.** `GET wss://router.agentruntime.io/v1/edge/connect` with `Authorization: Bearer <key>`. Never put the key
in the URL. A 401 means the key is wrong or revoked, a 503 that the platform could not check it; back off and retry
on both.

**Messages.** Text frames, each a JSON object with `"v":1`, a `type` and, where needed, an `id`. Ignore frames with
another `v` and frame types you do not know.

| Step | You send | You receive |
|---|---|---|
| After connecting | `{"v":1,"type":"hello","fw":"<firmware version>","capabilities":{…}}` | `{"v":1,"type":"welcome","endpoint_id":"ep_…","accepted":{…},"pending":{…}}` |
| Every 30 s | `{"v":1,"type":"pong"}` (echo the ping's `id` if it has one) | `{"v":1,"type":"ping"}` |
| A command arrives | `{"v":1,"type":"ack","id":"<command id>","status":"done","result":{…}}` or `…"status":"failed","error":"<code or message>"}` | `{"v":1,"type":"command","id":"…","resource":"relay1","command":"set_relay","args":{…},"ttl_ms":10000}` |
| Something happened | `{"v":1,"type":"event","resource":"relay1","event":"button_pressed","key":"<unique>","payload":{…}}` | |
| State changed | `{"v":1,"type":"state","resource":"relay1","state":{…}}` | |
| A desired state is set (after every `welcome` and on every change) | apply it, then `{"v":1,"type":"state",…}` | `{"v":1,"type":"desired","resource":"relay1","state":{"relay":true}}` |
| Outcomes the platform did not learn | the stored `ack` for each `id` you still remember | `welcome.recheck`: `["cmd_…", …]` |
| A message was refused | | `{"v":1,"type":"error","code":"…","message":"…"}` |
| The server closes you | | `{"v":1,"type":"close","reason":"revoked"}` (or `rotated`, `replaced`, `rekey`, `server_shutdown`) |
| A new key arrives (only if your hello said `rekey`) | store it in your next slot, then `{"v":1,"type":"rekey_ack","id":"rk_…"}` | `{"v":1,"type":"rekey","id":"rk_…","key":"are_…"}` |

`welcome.accepted` and `welcome.pending` map each resource key to the command names that are usable or waiting for
an admin's approval, for example `"accepted":{"relay1":["set_relay"]}`. A resource listed in `accepted` may send
events and state. The platform may send another `welcome` later (after an approval); replace the sets when it does.

`desired` names only the keys the platform wants set (a workflow, an agent or the Console set them; they passed the
resource's `state_schema`). Apply them, then report the state; the platform shows the device in sync when the
reported state equals the desired state on those keys. The same desired state arrives again after every reconnect,
so applying it must be idempotent. `welcome.recheck` lists command ids whose answer the platform never received (the
connection dropped after sending them): answer each one you still remember with the same `ack` you stored, without
running it again; send nothing for the others (their outcome stays `unknown`).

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
          "input_schema": { "type": "object", "properties": { "on": { "type": "boolean" } }, "required": ["on"] }
        }
      },
      "events": { "button_pressed": { "payload_schema": { "type": "object" } } },
      "state_schema": { "type": "object", "properties": { "relay": { "type": "boolean" } } }
    }
  ]
}
```

Names match `^[a-z][a-z0-9_]{0,62}$`; at most 32 resources, and 32 commands and 32 events per resource; `class` is
`read_only`, `undoable` or `final` (missing means `final`); each schema is a JSON Schema (draft 2020-12) object of at
most 16 KB with only local `$ref`s; no other fields; the whole document at most 128 KB (and the `hello` frame at most
64 KB).

**Rules your client must follow**

- Only send events and state for resources the last `welcome` accepted, and only events your document declares.
- Answer a repeated command `id` with the answer you gave the first time; do not run it again. The library remembers
  the last 32 ids per resource, including refusals.
- A command whose `ttl_ms` has passed by the time you would run it (elapsed since you received it ≥ `ttl_ms`, so
  `ttl_ms: 0` is always expired) is answered `failed` with error `expired` and not run.
- Give every event a unique `key` (the library uses a random boot id plus a counter); the platform drops duplicates
  by key.
- Reconnect after any disconnect with exponential backoff and jitter. After n consecutive failed connections
  (n = 0 after a `welcome`), wait a random time in [cap/2, cap] with cap = min(60 s, 2^(n+1) s): 1–2 s, 2–4 s, 4–8 s,
  8–16 s, 16–32 s, then 30–60 s. Never in a tight loop.
- After `close` with `rotated` or `replaced`, wait at least 30 s (the key is dead, or another connection holds it).
  After `close` with `rekey` (you just acked a new key), reconnect at once with the new key.
  After `close` with `revoked`, stop reconnecting until the key is changed.
- Drop the connection and reconnect when no frame arrives for 90 s (three missed pings), when the handshake does not
  finish in 30 s, or when no `welcome` arrives within 30 s of `hello`. Over MQTT the server sends no pings: MQTT
  keepalive (30 to 300 s) keeps the connection, so a transport that owns keepalive (`ownsKeepalive()`) skips the 90 s
  rule.
- Sleepy devices: the first `welcome` of a connection may carry `queued`, the number of queued commands the server
  sends now. Handle them, then send `{"v":1,"type":"sleep","for_s":N}` (1 to 604800) and close the connection. The
  server takes no new commands after a sleep frame (callers queue them) and drops a client still connected 10 s later.
- Stay under the limits: 64 KB per frame (a build may cap lower, never higher), 10 events per second (burst 50), 1 state update per second per resource
  (the library sends the latest), JSON nested at most 32 deep.
- Apply a `desired` state, then report your state; ignore one for a resource you do not have. Answer
  `welcome.recheck` ids from the same memory as repeated command ids (the last 32 per resource).
- Make physical commands idempotent where you can (set on or off, not toggle), because a dropped connection can
  leave a command's outcome unknown.

Error codes the library puts in `ack.error`: `expired`, `unknown_resource`, `unknown_command`, `invalid_args` (args
not an object), `busy` (more than 16 commands waiting), `result_too_large`, `failed` (handler returned false without
a message), or the handler's own message.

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

`hello` may carry `"device": {"hardware_id": "…", "lib": "my-port/0.1", "features": ["rekey"]}` (an object of at most
8 KB; feature names `[a-z][a-z0-9_]*`). Announce `rekey` only if you can store a new key so that it survives a power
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

## 4. Conformance checklist

A client is compatible when it passes all of these against the conformance server:

1. Connects with the key in the header and is refused with a bad key, without a fast retry loop.
2. Sends `hello` with a capability document that passes the platform's validation.
3. Answers `ping` within 10 seconds, every time, for an hour.
4. Runs a command and answers `ack` within its `ttl_ms`; answers a repeated `id` without running it again; refuses an
   expired command.
5. Sends an event with a unique key; a resent event with the same key starts no second workflow.
6. Sends state that passes its `state_schema`.
7. Reconnects with backoff and jitter after the server drops it, and stops after `close` `revoked`.
8. Stays within every limit under a burst test.
9. Applies a `desired` state and reports a state carrying it within 10 seconds (skipped when no resource declares a
   state schema with properties).
10. After a reconnect, answers a `welcome.recheck` id it remembers with its first `ack`, and leaves an id it never saw
    unanswered.

**Running it.** `cd conformance && go run .` (add `-quick` for a short desk run, `-addr 0.0.0.0:8787` to reach it
from a board). It prints the URL and test key, then:

- refuses the first two connection attempts with 401 and measures the retry gaps (check 1);
- validates `hello` with the platform's rules and answers `welcome` accepting every resource (check 2);
- pings every 30 s for the soak, an hour by default (check 3);
- sends the first declared command with arguments built from its schema (`-command`, `-args` to choose), repeats its
  id, then sends one with `ttl_ms: 0` (check 4);
- waits for an event, a state report and a burst of at least 50 events in one second, checking keys, schemas and
  limits on every frame (checks 5, 6, 8);
- drops the connection, refuses two attempts with 503, measures the gaps and looks for jitter, accepts, then sends
  `close` `revoked` and watches that the client stays away (check 7).

**MQTT.** `go run . -quick -mqtt` serves the checklist over MQTT over WebSocket at `/v1/edge/mqtt` (client id = the
endpoint id, password = the key, topics `edge/v1/<endpoint id>/up` and `/down`, QoS 1, clean sessions). Check 3 becomes
"stays connected through keepalive for the soak". Any other topic, a wildcard subscription or a retained publish gets
the client dropped, as the router does with MQTT 3.1.1 clients. Check 11 (both modes, optional): a sleep frame with
a valid `for_s`, then the client hangs up within 5 s.

**Over-the-air updates.** `go run . -quick -ota` runs five extra checks (O1-O5) instead: the `ota` block in `hello`,
refusing an image with a bad signature, a signed update's status sequence with a download cut off halfway (the client
must resume with `Range`), and after the restart `hello` with `ota {id, result: booted}` plus `confirmed`. The client
must trust the published test key "a" of `test/vectors/ota_vectors.json`.

What it cannot see: whether a repeated command really did not run again on the device (it checks that the answer is
the same), and whether the platform would start a second workflow for a duplicate key (it reports duplicates it
dropped).

## 5. Where builders get help

- This repository: examples, adapters, this guide, issues.
- New adapters and ports are welcome as pull requests, with the board added to the README and the conformance
  results attached.

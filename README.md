# AgentRuntime Edge for Arduino

Connect a board to [AgentRuntime](https://agentruntime.io). Workflows and agents send it commands, its events start
workflows, and its last reported state is kept. The board keeps one outbound TLS WebSocket to the platform: no
tunnel, no broker, no inbound port.

**Status:** 0.1.0. Compiled for Arduino-ESP32 core 4.0.0 (ESP32) and Arduino-Pico core 6.5.0 (Raspberry Pi Pico W,
Pico 2 W); not yet run on physical hardware or in Wokwi. The protocol core passes its host tests and the ten checks of
the conformance server in this repository.

Documentation: [Devices overview](https://docs.agentruntime.io/devices/overview),
[Arduino library](https://docs.agentruntime.io/devices/arduino-library),
[Compatibility and porting](https://docs.agentruntime.io/devices/compatibility-and-porting).

| Board | Adapter | State |
|---|---|---|
| ESP32 (Arduino-ESP32 core 4.0.0; other versions untested) | `EdgeEsp32Transport` (WiFiClientSecure + arduinoWebSockets) | Example compiles with core 4.0.0 (`esp32:esp32:esp32`): 1,184,416 bytes flash (90% of the default 1.25 MB app partition), 51,092 bytes static RAM; not yet run on a board |
| Raspberry Pi Pico W (RP2040; Arduino-Pico core 6.5.0, other versions untested) | `EdgePicoTransport` (BearSSL WiFiClientSecure + arduinoWebSockets) | Compiled, not yet run on hardware. `examples/PicoWRelayButton` compiles (`rp2040:rp2040:rpipicow`): 489,904 bytes flash, 72,980 bytes static RAM |
| Raspberry Pi Pico 2 W (RP2350, Arm; Arduino-Pico core 6.5.0) | `EdgePicoTransport` | Compiled, not yet run on hardware. `rp2040:rp2040:rpipico2w`: 473,448 bytes flash, 74,632 bytes static RAM. RISC-V mode (`arch=riscv`): compiles (523,396 bytes flash, 90,220 bytes static RAM), compile check only |
| Anything else | Write an `EdgeTransport` ([PORTING.md](PORTING.md)) | |

## Quick start (ESP32, Pico W, Pico 2 W)

1. Install the library. It is not in the Arduino Library Manager yet: download `AgentRuntimeEdge-0.1.0.zip` from the
   [GitHub release](https://github.com/agentruntime-io/edge-arduino/releases/tag/v0.1.0), then in the Arduino IDE
   choose **Sketch > Include Library > Add .ZIP Library**. Install its dependencies from the Library Manager:
   **ArduinoJson** 7 and **WebSockets** (Markus Sattler, 2.4 or newer). With arduino-cli:
   `arduino-cli lib install ArduinoJson WebSockets`, then `arduino-cli lib install --zip-path AgentRuntimeEdge-0.1.0.zip`
   (needs `library.enable_unsafe_install: true` in the arduino-cli config).
2. In the AgentRuntime Console, open **Devices** and choose **Add endpoint**. Copy the firmware line it shows once,
   `#define EDGE_KEY "are_…"`.
3. Open `examples/RelayButton` (ESP32) or `examples/PicoWRelayButton` (Pico W, Pico 2 W), paste that line over its
   `#define EDGE_KEY` line, set `WIFI_SSID` and `WIFI_PASS`, and upload it.

For the Pico boards, install the Arduino-Pico core first: add
`https://github.com/earlephilhower/arduino-pico/releases/download/global/package_rp2040_index.json` to the board
manager URLs and install **Raspberry Pi Pico/RP2040/RP2350** 6.5.0 (`arduino-cli core install rp2040:rp2040@6.5.0`),
then choose **Raspberry Pi Pico W** or **Raspberry Pi Pico 2W**.

```cpp
#include <WiFi.h>
#include <AgentRuntimeEdge.h>

AgentRuntimeEdge edge;
EdgeResource* relay;

void setup() {
  WiFi.begin("ssid", "password");
  while (WiFi.status() != WL_CONNECTED) delay(100);
  edge.begin("are_ep_…");                       // router.agentruntime.io:443, TLS
  relay = &edge.device("relay1", "Living room switch");
  relay->command("set_relay", R"({"type":"object","properties":{"on":{"type":"boolean"}},"required":["on"]})",
                 "undoable", [](JsonObject args, JsonObject result) {
                   digitalWrite(26, args["on"] ? HIGH : LOW);   // set, never toggle
                   result["relay"] = args["on"];
                   return true;                                // false + result["error"] = "…" to fail
                 });
  relay->event("button_pressed");
  relay->state(R"({"type":"object","properties":{"relay":{"type":"boolean"}}})");
}

void loop() {
  edge.loop();                                     // connect, reconnect, ping, commands, state
  // relay->emit("button_pressed", payload);       // when something happens
  // relay->report(stateDoc);                      // when the state changes
}
```

A workflow step then calls the `devices` tools: `device_command` with `set_relay {"on": true}` switches the relay and
returns the device's answer; a device trigger on `button_pressed` starts a workflow.

## What the library does for you

- Builds the capability document from `device()`, `command()`, `event()` and `state()`, checks it against the
  platform's rules before connecting, and sends it in `hello`.
- Runs commands from `loop()` and answers each with `ack`. A repeated command id (a retry) gets the first answer and
  the command does not run again; the last 32 ids per device are remembered. A command whose `ttl_ms` has passed is
  refused with `expired` and not run.
- Gives every event a unique key unless you pass one, and keeps to 10 events per second (burst 50). `emit()` returns
  false when an event is not sent; `lastError()` says why (`not_connected`, `not_accepted`, `unknown_event`,
  `rate_limited`, `too_large`).
- Sends state at most once a second per device (the latest wins) and again after every reconnect.
- Reconnects after any drop with exponential backoff and jitter, 1 to 60 seconds. After the platform closes the
  connection with `revoked`, it stops until you call `setKey()` with a different key.
- Verifies the server certificate against pinned roots (`src/edge/EdgeRootCA.h`). Command expiry uses relative
  milliseconds, so no clock is needed for it. On ESP32 no NTP is needed either: the default Arduino-ESP32 TLS does not
  check certificate dates. On the Pico boards BearSSL does check them, so before the first TLS connect the adapter
  starts NTP (`pool.ntp.org`, `time.nist.gov`) and waits up to 10 s without blocking `loop()`; if no answer comes it
  sets the clock to the firmware's build time and logs that.

Make physical commands idempotent (set on or off, never toggle): if the connection drops after a command is sent,
the platform cannot know whether it ran, and a retry must be harmless.

## Many boards: provisioning

To set up a batch of boards with one firmware image, create a **provisioning key** in the Console (Devices →
Provisioning) and flash that same key into every board:

```cpp
#define PROVISIONING_KEY "arp_pk_…"           // the same in every board of the batch
AgentRuntimeEdge edge;

void setup() {
  // connect Wi-Fi first
  edge.beginProvisioned(PROVISIONING_KEY);   // instead of edge.begin(EDGE_KEY)
  // declare devices as usual
}
```

On first boot the board sends the provisioning key and its hardware id (its factory MAC, `AA:BB:CC:DD:EE:FF`) to
`POST https://router.agentruntime.io/v1/edge/provision` and gets **its own endpoint key**, which it stores in NVS before
connecting with it. Every later boot uses the stored key; the provisioning key is never sent on the WebSocket and never
used again on that board.

- The provisioning key can only create endpoints, inside its use limit and expiry, with the project, tags and name
  pattern set on it. Revoke it in the Console when a batch is done or if it leaked; boards already set up keep working.
- With approval mode `admin`, a new board waits (`EdgeStatus::EnrollmentPending`) until an admin approves it in the
  Console; it retries with backoff and connects once approved.
- A board that provisions again with the same hardware id after it has connected is refused (`already_provisioned`)
  unless an admin pressed "Allow re-provisioning" on its endpoint (24 h, for factory resets). Refusals
  (`EdgeStatus::ProvisioningRefused`, detail = the code) are retried every 2.5 to 5 minutes.
- `edge.forgetStoredKey()` erases the stored key (factory reset).
- Other boards: `EdgeClient::beginProvisioned(provisioningKey, hardwareId, store, http)` with your own `EdgeKeyStore`
  (flash, EEPROM, file) and `EdgeHttpClient` (one HTTPS POST).

## Automatic key rotation

With a key store (every `beginProvisioned()` board, or `edge.useKeyStore(store)` before `edge.begin(key)`), the client
announces `rekey` in its `hello` and the platform rotates the endpoint key on the workspace's schedule (every 90 days
by default) with no downtime:

1. The platform sends a new key on the live connection. The library writes it to the store's **next** slot (committed)
   and answers `rekey_ack`. A key that cannot be stored is not acked: the old key keeps working.
2. The platform closes with reason `rekey`; the board reconnects **at once** with the new key.
3. After the first `welcome` with the new key, the library makes it the **current** key and empties the next slot
   (`EdgeStatus::KeyRotated`). The platform has stopped the old key.

At boot the next slot is tried first; if the platform refuses it (`401`, it discarded a key the board never confirmed),
the current key is used at once. A power cut at any step leaves the board with a key that works. A compiled-in key
given to `begin()` stays the last fallback; stored keys of another endpoint are ignored. Without a key store nothing
rotates by itself: the Console lists the endpoint for manual rotation ("Rotate now", then flash the new key).

**Hardening.** NVS is plain flash: anyone holding the board can read the endpoint key out. For production fleets turn
on ESP32 flash encryption with NVS encryption, and use the provisioning key's hardware-id allowlist or `admin` mode for
sensitive fleets. A stolen board is handled by revoking its endpoint.

## API

| Call | |
|---|---|
| `edge.begin(key, host = "router.agentruntime.io", port = 443, path = "/v1/edge/connect")` | Start; connects from `loop()` |
| `edge.device(key, name)` → `EdgeResource&` | Declare a device (keys match `^[a-z][a-z0-9_]{0,62}$`) |
| `r.command(name, inputSchema, actionClass, handler, description = nullptr)` | `actionClass`: `read_only`, `undoable` or `final` (missing = `final`) |
| `r.event(name, payloadSchema = {"type":"object"}, description = nullptr)` | |
| `r.state(stateSchema)` | |
| `r.emit(event, payload, key = nullptr)`, `r.emitJson(event, json, key)` | Send an event |
| `r.report(state)`, `r.reportJson(json)` | Report the current state |
| `r.onDesired(handler)` | Apply the desired state set in the cloud: `handler(desired, state)` gets only the keys to set, returns `true` when applied, may fill `state` with the device's reading; the library then reports the state (the last state with the desired keys set when `state` is left empty). Called from `loop()` after every welcome and every change, so make it idempotent |
| `edge.loop()` | Call often |
| `edge.ready()`, `edge.stopped()`, `edge.accepted(resource, command)`, `edge.pending(…)` | Connection and approval state |
| `edge.onStatus(cb)`, `edge.setLogger(fn)`, `edge.lastError()` | Diagnostics |
| `edge.beginProvisioned(provisioningKey, host, port)` (ESP32) | Use the key stored in NVS, else trade the provisioning key for one once (see above) |
| `edge.forgetStoredKey()`, `edge.hasKey()`, `edge.enrollmentPending()` | Provisioning state |
| `edge.setKey(key)`, `edge.setFirmwareVersion(fw)`, `edge.end()` | With a key store, `setKey()` also stores the key |
| `edge.useKeyStore(store)` (before `begin(key)`), `edge.rotatesKeys()` | Automatic key rotation for a compiled-in key (see above) |
| `edge.transport().useTls(false)`, `edge.transport().setCACert(pem)` | Adapter options, ESP32 and Pico (plain `ws://` only for the local test server) |
| `edge.transport().setNtpServers(a, b)`, `setNtpTimeoutMs(ms)`, `clockSource()` | Pico adapter: clock before TLS (`clockSourceName()` gives `ntp`, `build_time`, `already_set`) |

**Frame size.** The protocol allows frames up to 64 KB. Builds for RP2040 (Pico W, Pico 2 W) cap frames at 16 KB to
save RAM, so a capability document too large for one 16 KB `hello` stops at the first `loop()` with
`InvalidCapabilities` and `lastError()` "hello frame would be over 16 KB" instead of running out of memory. Change the
cap with `-DEDGE_MAX_FRAME_BYTES=<bytes>` (at most 65536). On both board families the WebSocket library drops the
connection on any incoming frame over 15 KB, so keep command arguments small.

New or changed commands after the first connection wait for an admin's approval in the Console; until then
`edge.pending("relay1", "set_relay")` is true and the platform does not send that command.

## Wokwi

`examples/RelayButton` has `diagram.json` (ESP32, relay module driving an LED, button on GPIO 4) and `wokwi.toml`.
Compile it into `examples/RelayButton/build` (the command is in `wokwi.toml`) and start the simulator from that
folder. The simulator's Wi-Fi is `Wokwi-GUEST` with no password.

## Conformance server

`conformance/` is a small Go program that plays the platform on your desk and runs the ten checks of the
compatibility checklist against any client, this library or your own:

```sh
cd conformance
go run . -quick                       # 2 s pings, 20 s soak; full run without -quick (an hour of pings)
go run . -quick -addr 0.0.0.0:8787    # reachable from a board on your network
```

Point the client at `ws://<your computer>:8787/v1/edge/connect` with key `are_ep_conformance_localtest` (in the example
sketch: uncomment `EDGE_TEST_SERVER`). That key is a fixed test value for the local server only; it is not an
AgentRuntime key and works nowhere else. When asked for a burst, type `b` in the serial monitor. To run it against the
host build of this library: `scripts/run-conformance.sh`.

The server also answers `POST /v1/edge/provision` for provisioning key `arp_pk_conformance_localtest` (`-provisioning-key`)
with the test endpoint key, and reports an optional check `P` when the client provisions: it must trade the key once,
then connect with the stored key. `PROVISION=1 scripts/run-conformance.sh` runs the host build that way.

## Tests

```sh
scripts/run-host-tests.sh       # protocol core on the desktop with a fake transport (C++17 compiler)
scripts/run-conformance.sh      # the core over real sockets against the conformance server (needs Go)
scripts/compile-boards.sh       # compile the examples for ESP32, Pico W, Pico 2 W (Arm and RISC-V) with arduino-cli
```

The host tests run twice: with the default 64 KB frame cap and with the 16 KB cap of the RP2040 build.

## Porting

The protocol core (`src/edge/EdgeClient.*`) is board-independent; network access goes through the small
`EdgeTransport` interface. To support another board, write an adapter; to support another language or firmware
system, port the core with identical behaviour. See [PORTING.md](PORTING.md).

## License

MIT, see [LICENSE](LICENSE).

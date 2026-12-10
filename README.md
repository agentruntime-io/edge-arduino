# AgentRuntime Edge for Arduino

Connect a board to [AgentRuntime](https://agentruntime.io). Workflows and agents send it commands, its events start
workflows, and its last reported state is kept. The board keeps one outbound TLS WebSocket to the platform: no
tunnel, no broker, no inbound port.

**Status:** 0.1.0. Compiled for Arduino-ESP32 core 4.0.0; not yet run on physical hardware or in Wokwi. The
protocol core passes its host tests and the ten checks of the conformance server in this repository.

Documentation: [Devices overview](https://docs.agentruntime.io/devices/overview),
[Arduino library](https://docs.agentruntime.io/devices/arduino-library),
[Compatibility and porting](https://docs.agentruntime.io/devices/compatibility-and-porting).

| Board | Adapter | State |
|---|---|---|
| ESP32 (Arduino-ESP32 core 4.0.0; other versions untested) | `EdgeEsp32Transport` (WiFiClientSecure + arduinoWebSockets) | Example compiles with core 4.0.0 (`esp32:esp32:esp32`): 1,183,380 bytes flash (90% of the default 1.25 MB app partition), 51,092 bytes static RAM; not yet run on a board |
| Anything else | Write an `EdgeTransport` ([PORTING.md](PORTING.md)) | |

## Quick start (ESP32)

1. Install the library. It is not in the Arduino Library Manager yet: download `AgentRuntimeEdge-0.1.0.zip` from the
   [GitHub release](https://github.com/agentruntime-io/edge-arduino/releases/tag/v0.1.0), then in the Arduino IDE
   choose **Sketch > Include Library > Add .ZIP Library**. Install its dependencies from the Library Manager:
   **ArduinoJson** 7 and **WebSockets** (Markus Sattler, 2.4 or newer). With arduino-cli:
   `arduino-cli lib install ArduinoJson WebSockets`, then `arduino-cli lib install --zip-path AgentRuntimeEdge-0.1.0.zip`
   (needs `library.enable_unsafe_install: true` in the arduino-cli config).
2. In the AgentRuntime Console, open **Devices** and choose **Add endpoint**. Copy the firmware line it shows once,
   `#define EDGE_KEY "are_…"`.
3. Open `examples/RelayButton`, paste that line over its `#define EDGE_KEY` line, set `WIFI_SSID` and `WIFI_PASS`,
   and upload it.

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
- Verifies the server certificate against pinned roots (`src/edge/EdgeRootCA.h`). No NTP is needed: the default
  Arduino-ESP32 TLS does not check certificate dates, and command expiry uses relative milliseconds.

Make physical commands idempotent (set on or off, never toggle): if the connection drops after a command is sent,
the platform cannot know whether it ran, and a retry must be harmless.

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
| `edge.setKey(key)`, `edge.setFirmwareVersion(fw)`, `edge.end()` | |
| `edge.transport().useTls(false)`, `edge.transport().setCACert(pem)` | ESP32 adapter options (plain `ws://` only for the local test server) |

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

## Tests

```sh
scripts/run-host-tests.sh       # protocol core on the desktop with a fake transport (C++17 compiler)
scripts/run-conformance.sh      # the core over real sockets against the conformance server (needs Go)
```

## Porting

The protocol core (`src/edge/EdgeClient.*`) is board-independent; network access goes through the small
`EdgeTransport` interface. To support another board, write an adapter; to support another language or firmware
system, port the core with identical behaviour. See [PORTING.md](PORTING.md).

## License

MIT, see [LICENSE](LICENSE).

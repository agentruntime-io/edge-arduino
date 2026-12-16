# AgentRuntime Edge for Arduino

Connect a board to [AgentRuntime](https://agentruntime.io). Workflows and agents send it commands, its events start
workflows, and its last reported state is kept. The board keeps one outbound TLS WebSocket to the platform: no
tunnel, no broker, no inbound port.

**Status:** 0.5.0 gives the full build and the **Lite build** one sketch API: a sketch changes build by changing only
its `#include` line (see "Full or Lite"). Sketches for 0.4.x need small changes (see "Upgrading from 0.4.x"); nothing
changes on the wire, so boards on 0.4.0 keep working. Boards on 0.3.0 or older reconnect about every 90 seconds while
idle, so update them (see "Upgrading from 0.3.x"), and the platform refuses 0.1.x boards with `unsupported_version`
(see "Upgrading from 0.1.x"). On ESP32, build the full build with the "Minimal SPIFFS" partition scheme; Lite fits the
default partition. Compiled for Arduino-ESP32 core 4.0.0 (ESP32), Arduino-Pico core 6.5.0 (Raspberry Pi Pico W, Pico 2
W) and ESP8266 Arduino core 3.1.2 (NodeMCU, Wemos D1 mini). The protocol core passes its host tests, the ten checks of
the conformance server and the reliability checks RC1-RC10 on the desktop, over WebSocket and MQTT, and the Lite build
passes the ten checks and the compact checks C1-C11, except C8, which needs a journal. Not run on a board or against
`router.agentruntime.io` with 0.5.0. On ESP32, 0.2.0 ran against production in Espressif QEMU (Arduino-ESP32 core
3.3.12): it connected, a button event started a workflow, and the workflow's commands reached the board. Not yet run
on physical hardware.

Documentation: [Devices overview](https://docs.agentruntime.io/devices/overview),
[Arduino library](https://docs.agentruntime.io/devices/arduino-library),
[Compatibility and porting](https://docs.agentruntime.io/devices/compatibility-and-porting).

| Board | Adapter | State |
|---|---|---|
| ESP32 (Arduino-ESP32 core 4.0.0; also run with 3.3.12) | `EdgeEsp32Transport` (WiFiClientSecure + arduinoWebSockets) | Full build with core 4.0.0 (`esp32:esp32:esp32`): `examples/RelayButton` 1,267,036 bytes flash (96% of the default 1.25 MB app partition), 51,700 bytes static RAM. Use the "Minimal SPIFFS" partition scheme (1.9 MB app) for the full build: `RelayButton` 64%, `ReliableDispenser` 1,269,176 (64%), `ProvisionedRelay` 1,303,216 (66%), `OtaRelay` 1,332,672 (67%). The Lite build (`examples/ProfileRelayButton`, 1,160,204 / 56,260, 88%) fits the default partition, also on the ESP32-C3. 0.2.0 ran against production in Espressif QEMU (core 3.3.12); not yet run on a physical board |
| ESP32 over MQTT (same core) | `EdgeEsp32MqttTransport` (ESP-IDF esp-mqtt, MQTT over secure WebSocket) | `examples/MqttSleepySensor` compiles (`esp32:esp32:esp32`, Minimal SPIFFS): 1,214,264 bytes flash, 51,636 bytes static RAM. Passes the conformance checklist and the reliability checks over MQTT with the host client (`MQTT=1 scripts/run-conformance.sh`); not yet run on a board, and MQTT is not yet switched on at `router.agentruntime.io` |
| Raspberry Pi Pico W (RP2040; Arduino-Pico core 6.5.0, other versions untested) | `EdgePicoTransport` (BearSSL WiFiClientSecure + arduinoWebSockets) | Compiled, not yet run on hardware. `examples/PicoWRelayButton` (with the LittleFS store) compiles (`rp2040:rp2040:rpipicow`): 564,756 bytes flash, 73,844 bytes static RAM |
| Raspberry Pi Pico 2 W (RP2350, Arm; Arduino-Pico core 6.5.0) | `EdgePicoTransport` | Compiled, not yet run on hardware. `rp2040:rp2040:rpipico2w`: 545,068 bytes flash, 76,340 bytes static RAM. RISC-V mode (`arch=riscv`): 606,272 bytes flash, 91,844 bytes static RAM, compile check only |
| ESP8266 (ESP-12E/F: NodeMCU, Wemos D1 mini; ESP8266 Arduino core 3.1.2) | `EdgeEsp8266Transport` (BearSSL WiFiClientSecure + arduinoWebSockets) | Compiled, not yet run on hardware. `examples/ESP8266RelayButton` (with the LittleFS store) compiles (`esp8266:esp8266:nodemcuv2`): 485,164 bytes code in flash, 37,984 bytes static RAM (of 80 KB). WebSocket only: no MQTT, no over-the-air updates, no `beginProvisioned()` |
| Anything else | Write an `EdgeTransport` ([PORTING.md](PORTING.md)) | |

## Quick start (ESP32, Pico W, Pico 2 W, ESP8266)

1. Install the library: search for **AgentRuntimeEdge** in the Arduino Library Manager, which also installs its
   dependencies **ArduinoJson** 7 and **WebSockets** (Markus Sattler, 2.4 or newer). With arduino-cli:
   `arduino-cli lib install AgentRuntimeEdge`. In Wokwi, add `AgentRuntimeEdge` to `libraries.txt`. Without the Library
   Manager, download `AgentRuntimeEdge-0.5.0.zip` from the
   [GitHub release](https://github.com/agentruntime-io/edge-arduino/releases/tag/v0.5.0) and choose
   **Sketch > Include Library > Add .ZIP Library**.
2. In the AgentRuntime Console, open **Devices** and choose **Add endpoint**. Copy the firmware line it shows once,
   `#define EDGE_KEY "are_…"`.
3. Open `examples/RelayButton` (ESP32, Pico W, Pico 2 W, ESP8266), paste that line over its `#define EDGE_KEY` line, set
   `WIFI_SSID` and `WIFI_PASS`, and upload it. `examples/PicoWRelayButton` and `examples/ESP8266RelayButton` add a file
   store in flash, so commands and events also survive a restart.

For the Pico boards, install the Arduino-Pico core first: add
`https://github.com/earlephilhower/arduino-pico/releases/download/global/package_rp2040_index.json` to the board
manager URLs and install **Raspberry Pi Pico/RP2040/RP2350** 6.5.0 (`arduino-cli core install rp2040:rp2040@6.5.0`),
then choose **Raspberry Pi Pico W** or **Raspberry Pi Pico 2W**.

For ESP8266 boards, add `https://arduino.esp8266.com/stable/package_esp8266com_index.json` to the board manager URLs
and install **esp8266** 3.1.2 (`arduino-cli core install esp8266:esp8266@3.1.2`), then choose **NodeMCU 1.0 (ESP-12E
Module)** (also right for the LoLin NodeMCU V3) or **LOLIN(WEMOS) D1 R2 & mini**, and keep the default Flash Size
(4 MB with a 2 MB FS: the example keeps its journal and persistent events there). NodeMCU boards with a CH340 USB chip
need its driver on Windows and older macOS. The ESP8266 has about 80 KB of RAM: a sketch gets about 40 KB of heap
after Wi-Fi, and the TLS connection to the platform takes about half of that (BearSSL needs a 16 KB receive buffer
because the platform's load balancer does not negotiate smaller TLS records). Keep commands, events and schemas small.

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
                 "undoable", [](const EdgeArgs& args, EdgeResult& result) {
                   bool on = args.getBool("on");
                   digitalWrite(26, on ? HIGH : LOW);   // set, never toggle
                   result.set("relay", on);
                   return true;                        // or result.fail("why"); return false;
                 });
  relay->event("button_pressed");
  relay->state(R"({"type":"object","properties":{"relay":{"type":"boolean"}}})");
}

void loop() {
  edge.loop();                                     // connect, reconnect, ping, commands, state
  // EdgeFields<32> state;                        // 32 bytes of room for the values
  // state.set("relay", true);
  // relay->report(state);                        // when the state changes
  // relay->emit("button_pressed");               // when something happens (values: emit("…", fields))
}
```

A workflow step then calls the `devices` tools: `device_command` with `set_relay {"on": true}` switches the relay and
returns the device's answer; a device trigger on `button_pressed` starts a workflow.

## Full or Lite

The library has two builds. Your sketch is the same for both; the `#include` line picks one:

```cpp
#include <AgentRuntimeEdge.h>        // the full build
#include <AgentRuntimeEdgeLite.h>    // the Lite build
```

Start with the full build. Change to Lite when the firmware does not fit the board, or when the board runs out of
memory.

| | Full | Lite |
|---|---|---|
| Commands, events, state, desired state, device profiles | yes | yes |
| Events wait in RAM while the board is offline | yes | yes |
| Remembers commands and events across a restart (class `final` commands, persistent events, `onInterrupted`) | yes | no |
| Over-the-air updates, MQTT, provisioning, automatic key rotation | yes | no |
| Lambdas that capture variables | yes | no: use globals, or pass a pointer (below) |
| Needs the ArduinoJson library | yes | no |
| Talks to the platform in | JSON | the compact binary protocol |

If a sketch uses something Lite does not have, it stops compiling with Lite, and the error names the feature and says
to include `AgentRuntimeEdge.h`. Include only one of the two headers; both in one sketch is an error.

Two differences show only at run time:

- Lite refuses a `final` command with `journal_required` instead of running it, because it cannot remember it across a
  restart.
- Lite has a fixed amount of room for everything: 48 bytes for the values of an event or a state, 96 for a result, and
  768 for the description of the whole device, unless you change the "Lite sizes" below. A larger event is refused
  (`emit()` returns `rejected_size`), a larger state too (`report()` returns false), a larger result is answered
  `result_truncated` without its values, and with a larger description the board reports `invalid_capabilities` and does
  not connect.

### Handlers and values

A command handler reads its arguments from `EdgeArgs` and puts its answer in `EdgeResult`:

```cpp
bool setPump(const EdgeArgs& args, EdgeResult& result) {
  int speed = args.getInt("speed", 50);               // 50 when the field is missing
  EdgeArgs limits = args.object("limits");            // a nested object
  EdgeArray steps = args.array("steps");              // an array: steps.length(), steps.getInt(0)
  if (speed > limits.getInt("max", 100)) {
    result.fail("too_fast");                          // the command failed, and why
    return false;
  }
  result.set("speed", speed);
  return true;
}
```

Values you send, with an event or a state, go into `EdgeFields<N>`. N is the room in bytes; a list is an `EdgeList<N>`:

```cpp
EdgeFields<96> values;
values.set("temperature", 21.5);
EdgeList<32> levels;
levels.add(1);
levels.add(2);
values.set("levels", levels);
EdgeEmit e = sensor->emit("measured", values);
if (!e.ok()) Serial.println(e.name());                // for example rejected_size: the values did not fit
```

| Read | Write |
|---|---|
| `has`, `getBool`, `getInt`, `getUint`, `getFloat`, `getString`, `getBytes`, `getEnum` | `set`, `setBytes`, `setEnum` (a list: `add`, `addBytes`, `addEnum`) |
| `object("x")`, `array("x")` | `set("x", fields)`, `set("x", list)` |
| `value("x")`: a value of any type | `set("x", args.value("x"))` passes it on unchanged |

A getter gives its default when the field is missing or has another type. `getString` gives an `EdgeStr`: it points into
the received message and has no closing zero, so use `.equals("on")` or `.copy(buffer, sizeof buffer)`.

To give a handler an object of yours in both builds, pass a pointer:

```cpp
bool setPin(void* pin, const EdgeArgs& args, EdgeResult&) { digitalWrite(*(int*)pin, args.getBool("on")); return true; }
relay->command("set", schema, "undoable", setPin, &relayPin);
```

### Describe the device in the sketch, or with a profile

- **In the sketch** (`examples/RelayButton`): `device()`, `command()`, `event()` and `state()` with JSON Schema strings,
  as in the quick start. Fields go by name.
- **With a profile** (`examples/ProfileRelayButton`): publish a profile in the Console (**Devices > Profiles**) and
  download its Arduino header. The board sends only the profile's number, version and an 8-byte hash when it connects.
  The header has a constant for every resource, command, event and field. **Save as profile** in the Console turns a
  device described in a sketch into a profile.

  ```cpp
  #include "relay_button_profile.h"   // generated from the published profile
  namespace P = RelayButton::Relay1;
  // setup():
  edge.useProfile(RelayButton::kProfile);
  edge.onCommand(P::index, P::SetRelay::id, [](const EdgeArgs& a, EdgeResult& r) {
    r.set(P::SetRelay::Result::Relay, a.getBool(P::SetRelay::On));
    return true;
  });
  edge.begin(EDGE_KEY);               // loop(): edge.loop();
  ```

Both ways work in both builds. With a profile an enum is its index (`getEnum`, `setEnum`, and the constants in the
header) and bytes are bytes; described in the sketch, an enum is its text and bytes are base64 text.

With a profile, read and write the fields inside an object with the constants in the header, not with their names:

```cpp
namespace C = Heater::Boiler::Configure;                           // from the generated header
EdgeArgs limits = args.object(C::Limits);
int low = limits.getInt(C::LimitsFields::Low);                     // limits.getInt("low") finds nothing
```

If a later version of the profile adds a value to an enum, a board with the older header refuses a command that uses it
(`invalid_args`), and the handler does not run. The exception is an enum inside an object with Lite: the handler gets
the new number, so check it there. Include the library before the profile header; with Lite the header is then smaller.

Profile headers downloaded before 0.5.0 lack the names of enum values and nested fields. Lite does not need them. The
full build does: a profile with `enum`, `object` or `array` fields stops with `invalid_capabilities` and
`profile_header_outdated` until you download the header again.

### Lite sizes

Lite keeps everything in arrays of a fixed size. Change them with `#define`s before the `#include`
(`src/edge/lite/EdgeLiteConfig.h`: resources, commands, events, the receive and send buffers, the RAM outbox, the
answer window, the result's room). If two files of one sketch set different sizes, the sketch does not link.

`examples/RelayButton` in both builds, with only the `#include` changed (compiled, not yet run on a board):

| Board | Full: flash / static RAM | Lite: flash / static RAM |
|---|---|---|
| ESP32 | 1,267,036 / 51,700 | 1,161,396 / 56,268 |
| ESP32-C3 | 1,359,385 / 40,668 | 1,248,065 / 45,244 |
| Raspberry Pi Pico W | 536,544 / 73,540 | 475,872 / 78,148 |
| ESP8266 | 452,300 / 37,312 | 386,104 / 36,924 |

Lite's own code allocates nothing on the heap after `begin()`. The WebSocket library under it (arduinoWebSockets) still
allocates a buffer for each message it receives and frees it again, and so does the TLS library when it connects. The
full build allocates about 11 KB at run time on top of that, so Lite leaves more free heap even where its static RAM is
higher. Over the air, Lite's hello is 94 bytes (733 in JSON), a command 25 and its ack 12 (154 and 92), and an idle
connection costs about 138 KB a day (the device pings after two minutes of silence).

## Upgrading from 0.4.x

0.5.0 gives the full build and the Lite build the same sketch API, so a sketch changes build by changing its
`#include` line. That changes how handlers, events and state are written in the full build, and a few names in Lite.
Nothing changes between the board and the platform: boards that run 0.4.0 keep working, and you can update them when it
suits you.

A command handler, before and after:

```cpp
// 0.4.x, full build
relay->command("set_relay", schema, "undoable", [](JsonObject args, JsonObject result) {
  if (jammed) {
    result["error"] = "jammed";
    return false;
  }
  relayOn = args["on"];
  result["relay"] = relayOn;
  return true;
});
```

```cpp
// 0.5.0, both builds
relay->command("set_relay", schema, "undoable", [](const EdgeArgs& args, EdgeResult& result) {
  if (jammed) {
    result.fail("jammed");
    return false;
  }
  relayOn = args.getBool("on");
  result.set("relay", relayOn);
  return true;
});
```

An event and a state, before and after:

```cpp
// 0.4.x, full build
JsonDocument p;
p["count"] = ++presses;
relay->emit("button_pressed", p);
```

```cpp
// 0.5.0, both builds
EdgeFields<32> p;                  // room for 32 bytes of values
p.set("count", ++presses);
relay->emit("button_pressed", p);  // relay->report(p) for a state
```

| 0.4.x | 0.5.0 |
|---|---|
| `onDesired([](JsonObject desired, JsonObject state) { … })` | `onDesired([](const EdgeArgs& desired, EdgeResult& state) { … })` |
| `args["a"]["b"]`, `args["list"][0]` | `args.object("a").getInt("b")`, `args.array("list").getInt(0)` |
| `emitJson()`, `reportJson()` | `emit()`, `report()` with `EdgeFields` |
| `onInterrupted([](const EdgeInterrupted& c) { return EdgeVerdict::done("{…}"); })` | `onInterrupted([](const EdgeInterrupted& c, EdgeResult& result) { result.set(…); return EdgeVerdict::Done; })` |
| `EdgeVerdict::failed("why")`, `EdgeVerdict::unknown()` | `result.fail("why")` and `EdgeVerdict::Failed`, `EdgeVerdict::Unknown` |
| `emit()` before `begin()` was kept | it returns `not_accepted`; call `begin()` first |
| Lite: `AgentRuntimeEdgeLite`, `EdgeLiteResource` | `AgentRuntimeEdge`, `EdgeResource` |
| Lite: `onStatus([](EdgeLiteStatus s, uint8_t code) { … })` | `onStatus([](EdgeStatus s, const char* detail) { … })`, with `edgeStatusName(s)` |
| Lite: `getRaw()`, `setRaw()` | `value()`, and `set()` with what it returns |
| Lite: `#define EDGE_LITE_HEARTBEAT_S 60` | `edge.setHeartbeat(60)` |
| Examples `LiteRelayButton`, `LiteDynamicRelay` | `ProfileRelayButton`, `RelayButton` |

A sketch with a profile: download the profile's Arduino header again if the profile has `enum`, `object` or `array`
fields. The full build refuses an older header of such a profile with `profile_header_outdated`. With Lite the older
header keeps working. The new header also works with 0.4.0.

## Upgrading from 0.3.x

0.4.0 and the platform release that ships with it change who keeps the connection alive: the board now sends a ping
after `heartbeat_s` seconds without a frame from the platform (120 by default, from `welcome`) and reconnects if
nothing arrives within another 30 seconds. The platform no longer pings, so a board on 0.3.0 or older drops the
connection after 90 idle seconds and reconnects; its commands and events still work, but update it. What else changed in the full build:

- `edge.setHeartbeat(seconds)` asks the platform for another interval (it clamps it, 30 to 240 seconds by default).
- `edge.useProfile(...)` announces a profile published in the Console instead of the capability document, with the
  header the Console generates (see "Full or Lite").
- A command missing a field its schema marks required is refused `invalid_args` and not run.
- A volatile command whose result does not fit is answered `result_truncated`; `result_too_large` is gone.
- After the platform refuses the profile (`unknown_profile`, `profile_mismatch`, `profile_not_allowed`), the board
  waits 150 to 300 seconds before it tries again.

To keep using the default ESP32 partition, move the sketch to the Lite build if it does not need the journal, OTA,
MQTT, provisioning or key rotation.

## Upgrading from 0.1.x

Version 2 of the protocol changes what goes over the wire, and the platform speaks only version 2, so update every
board. A 0.1.x board connects and is dropped at once; it logs only `disconnected` (0.2.0 logs the platform's
`server error unsupported_version` in such a case). In the sketch:

- `emit()` returns an `EdgeEmit` instead of a `bool`: `if (r.emit(...))` becomes `if (r.emit(...).ok())`, and
  `edge.lastError()` after a refused `emit()` becomes the result's `.name()`.
- Events wait in an outbox until the platform acknowledges them, also while the board is offline (0.1.x refused them
  with `not_connected`). See "Reliability".
- On ESP32 the journal and the persistent outbox are kept in NVS; `edge.useFileStore(LittleFS)` moves them to a file
  system.
- The firmware is larger: `examples/RelayButton` takes 96% of the default 1.25 MB app partition with core 4.0.0. If a
  sketch no longer fits, pick the "Minimal SPIFFS" partition scheme.

## What the library does for you

- Builds the capability document from `device()`, `command()`, `event()` and `state()`, checks it against the
  platform's rules before connecting, and sends it in `hello`.
- Runs commands from `loop()` and answers each with `ack`. A repeated command id (a retry) gets the first answer with
  `replayed: true` and the command does not run again: from the persistent journal for commands the platform tracks
  there (class `final`, delivery `confirmed`), else from the last 32 ids per device in RAM. A command for another
  session, or whose `ttl_ms` has passed, is refused and not run.
- Keeps every event in an outbox until the platform acknowledges it, sends it again after a reconnect (oldest first,
  within the rate limits), and gives it an id of its own. Persistent events survive a restart. `emit()` returns an
  `EdgeEmit` that says what became of the event (see "Reliability").
- Sends state at most once a second per device (the latest wins) and again after every reconnect.
- Reconnects after any drop with exponential backoff and jitter, 1 to 60 seconds. After the platform closes the
  connection with `revoked`, it stops until you call `setKey()` with a different key.
- Verifies the server certificate against pinned roots (`src/edge/EdgeRootCA.h`). Command expiry uses relative
  milliseconds, so no clock is needed for it. On ESP32 no NTP is needed either: the default Arduino-ESP32 TLS does not
  check certificate dates. On the Pico boards and ESP8266 BearSSL does check them, so before the first TLS connect the adapter
  starts NTP (`pool.ntp.org`, `time.nist.gov`) and waits up to 10 s without blocking `loop()`; if no answer comes it
  sets the clock to the firmware's build time and logs that.

Make physical commands idempotent (set on or off, never toggle) where you can. Commands that must not run twice
(dispense, unlock) get class `final`: the platform tracks them in the board's journal and reports "uncertain"
instead of guessing when it cannot know (see "Reliability").

## Reliability

Protocol version 2 adds what keeps commands and events safe across dropped connections, router restarts, outages and
power cuts (the platform's Edge reliability design):

**Delivery policies.** Each command has a delivery preset; the platform picks one from the class unless you declare
another (only stricter):

```cpp
EdgeCommandOptions o;
o.delivery = "confirmed";      // online_only, queue_until_expiry, desired_state or confirmed
o.maxTriggerAgeS = 120;        // refused when the workflow's trigger event is older (optional)
// o.maxQueueS, o.tracking = "journal", o.retry = "never": stricter overrides
r.command("dispense", schema, "final", handler, "Dispense one item", o);
```

| Class | Default delivery | What the board does |
|---|---|---|
| `read_only` | `online_only` | runs it now, remembers the answer in RAM |
| `undoable` | `queue_until_expiry` | the same; the platform may queue it while the board is away |
| `final` | `confirmed` | **journal-tracked**: before running, the board writes the command to its journal (and reports `received`, then `executing`); after, it writes the outcome and acks. A repeat is answered from the journal, also after a restart. If power fails between the two writes, the platform shows the command **interrupted** (uncertain), never failed; `onInterrupted()` may settle it after the restart |

**The journal and the store.** The journal (8 slots in NVS on ESP32, 16 with a file store) and the persistent
outbox live in an `EdgeDurableStore`. `AgentRuntimeEdge` on ESP32 uses NVS by default. With LittleFS mounted you can
use it instead (more slots, 20 times the flash write budget): `LittleFS.begin(); edge.useFileStore(LittleFS);`. The
Pico W, Pico 2 W and ESP8266 have no store until you call `useFileStore()` with a Flash Size that has an FS partition;
without one, journal-tracked commands are unavailable (the Console shows "journal required"; an admin may accept a
weaker guarantee) and events stay in RAM. On ESP8266 a file store gets 8 journal slots and 16 persistent outbox slots,
and the RAM outbox 16 records / 4 KB (ESP32 64 / 16 KB, RP2040 32 / 8 KB). `edge.setJournalSlots(4…64)` and `edge.setOutboxCapacity(ramRecords, ramBytes,
persistentSlots)` change the sizes (call before `begin()`). `edge.wipeDurableStore()` forgets everything (a factory
reset: the platform then sees a new generation of the board).

**The resolver.** After a power cut in the middle of a journal-tracked command:

```cpp
edge.onInterrupted([](const EdgeInterrupted& in, EdgeResult& result) {   // once per interrupted command, after boot
  if (motorCounterMoved()) return result.set("items", 1), EdgeVerdict::Done;
  if (motorNeverStarted()) return result.fail("not_started"), EdgeVerdict::Failed;
  return EdgeVerdict::Unknown;                           // stays "interrupted" for a person to check
});
```

**Events.** Every event waits in the outbox until the platform has stored it. Declare how it is kept:

```cpp
EdgeEventOptions o;
o.durability = EdgeDurability::Persistent;   // in flash until acknowledged; default Ram
o.fallbackRam = true;                         // persistent only: keep in RAM when it cannot be written
o.overflow = EdgeOverflow::DropNewest;        // when full: refuse new ones (default DropOldest)
o.maxAgeS = 600;                              // drop it unsent after 10 minutes of uptime
r.event("door_opened", nullptr, "The door opened", o);

EdgeEmit e = r.emit("door_opened");
if (!e.ok()) Serial.println(e.name());        // persisted, buffered_volatile, rejected_capacity, rejected_budget,
                                              // rejected_size, storage_failed, rejected_rate, not_accepted
```

Events emitted while offline are sent after the next connect, oldest first. Records dropped on overflow or age are
reported to the platform as a drop report, so a gap in the device's history is never silent. Flash writes are
budgeted (60 an hour, burst 20 in NVS; 1200 an hour, burst 60 with a file store) so a chatty sketch cannot wear the
flash out; `rejected_budget` says the budget is spent. `r.stateHistory(EdgeStateHistory::Ram)` (or `Persistent`)
records every changed `report()` as its own record, so on/off/on while offline arrives as three history rows.

**Storage health.** `edge.storageHealthJson()` is the block the board reports in `hello` and in health frames:
journal slots free and blocked, outbox use, budget left, drops, and `degraded` (`budget_low`, `budget_exhausted`,
`journal_full`, `storage_failed`, `outbox_full`). The Console shows it on the device page.

**Router restarts.** A router shutting down closes connections with a reconnect hint; the board waits exactly that
long (no backoff step), so a fleet does not reconnect all at once.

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

## Over-the-air updates (ESP32)

The workspace signs firmware with its own key (`agentruntime firmware keygen | sign | upload`; the private key never
reaches the platform) and starts a rollout in the Console. Firmware that trusts the public key takes the update by
itself:

```cpp
static const char SIGNING_KEY[] = R"(-----BEGIN PUBLIC KEY-----
…the workspace's signing public key (ECDSA P-256)…
-----END PUBLIC KEY-----
)";

edge.setFirmwareVersion("1.4.0");           // must equal the "version" in the image's signed manifest
edge.enableOta("pump-ctl", SIGNING_KEY, 3); // product name, trusted key, this image's security_version
edge.addOtaKey(NEXT_SIGNING_KEY);           // optional: a second trusted key for a key changeover
edge.onOta([](const EdgeOtaOffer& o) {      // optional: return false to defer (offered again in 15 minutes)
  return !busy;
});
```

What happens (`examples/OtaRelay`):

1. `hello` announces `ota`: product, target (the chip, e.g. `esp32`, `esp32s3`), the trusted key ids, the security
   version and the update slot's size. The platform only offers images that fit all of these.
2. An offer is checked before anything is downloaded, in this order: the manifest names a trusted key
   (`untrusted_key`), the ECDSA P-256 signature over the exact manifest bytes (`bad_signature`), the manifest is valid
   canonical JSON (`invalid_manifest`), product (`wrong_product`), target (`wrong_target`), security version not lower
   than the stored one (`security_version_too_low`), size fits the slot (`too_large`). Free heap under 60 KB:
   `low_memory`. Refusals are reported as `ota_status` `failed` with that error.
3. `onOta` (if set) may defer. Then the image streams from the router (`GET /v1/edge/firmware/<id>` with the endpoint
   key, a second TLS client with the same pinned roots) into the other app slot, SHA-256 computed while writing.
   Progress goes up every 10%; a dropped download resumes with `Range` (5 tries); `ota_cancel` stops it. Only a
   matching hash (else `hash_mismatch`) and a valid app image (else `write_failed`) switch the boot slot.
4. The board restarts into the new image. The first `hello` says `ota: {id, result: "booted"}` and the new `fw`; after
   the first `welcome` the library confirms the image, stores its security version and sends `confirmed`.
5. If the new image does not reach a `welcome` within 3 boots or 10 minutes, the board boots the old image again and
   reports `rolled_back`. With the Arduino-ESP32 bootloader's app rollback (on in cores 3.x and 4.0) a reset before
   the first welcome already rolls back (see PORTING.md, "Over-the-air updates on ESP32").

**Partitions.** The default 4 MB table ("Default 4MB with spiffs") has two app slots of 1.25 MB (1,310,720 bytes);
with protocol v2 `examples/OtaRelay` (about 1.32 MB) no longer fits, so build OTA sketches with "Minimal SPIFFS
(1.9MB APP with OTA/128KB SPIFFS)" (Tools > Partition Scheme, or `--fqbn esp32:esp32:esp32:PartitionScheme=min_spiffs`) or
a custom `partitions.csv` with two `ota_0`/`ota_1` app partitions of equal size and an `otadata` partition. A table
without a second app slot cannot take updates (`ota` is not announced). Every image you deliver over the air must call
`enableOta()` itself, or it can never be updated again (and is rolled back at its next reset).

**Security version.** `security_version` is the anti-downgrade number. The board keeps the highest confirmed one in
NVS (namespace `ar_ota`) and refuses any image with a lower number, so raise it when an old image must never be
installed again (a security fix). Images that should stay interchangeable (and a fleet "Roll back") keep the same
number.

**Hardening.** The library checks signatures before booting anything, but physical attacks are the customer's job:
turn on ESP32 secure boot (the bootloader then also checks each app's signature) and flash encryption for production
boards, and use eFuse anti-rollback (`CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK`, needs a custom bootloader build) if the
security version must survive someone erasing NVS. Pico W, Pico 2 W and ESP8266: over-the-air updates are not supported
yet; `enableOta()` returns false there and nothing is announced.

## MQTT and sleepy boards (ESP32)

Battery and telemetry boards can use MQTT instead of the WebSocket: same key, same declarations, same frames.
`AgentRuntimeEdgeMqtt` connects with the ESP-IDF esp-mqtt client built into the Arduino-ESP32 core (no extra library)
over secure WebSocket to `wss://router.agentruntime.io/v1/edge/mqtt`. The client id is the endpoint id (taken from
the key), the password is the key; frames go on `edge/v1/<endpoint id>/up` and come on `/down`, QoS 1. MQTT keepalive
(60 s by default, `transport().setKeepalive(30…300)`) replaces ping frames.

A sleepy board wakes, connects, reports, handles the commands the platform queued for it while it slept, says how
long it sleeps, and deep-sleeps:

```cpp
AgentRuntimeEdgeMqtt edge;
// setup(): edge.begin(EDGE_KEY); declare devices as usual
// loop():
edge.loop();
if (reported && edge.idle()) {           // welcome.queued commands handled, nothing left to send
  edge.sleep(15 * 60);                   // the Console shows "asleep until about ..."
  esp_sleep_enable_timer_wakeup(15 * 60 * 1000000ULL);
  esp_deep_sleep_start();
}
```

Callers reach a sleeping board by queueing: `device_command` with `queue_for_s` keeps the command until the board's
next wake; without it they get `not_connected` with `asleep_until`. `sleep()` works on the WebSocket client too. See
`examples/MqttSleepySensor`. Local MCP servers (`agentruntime connect`) need the WebSocket; over MQTT they are left
out of the welcome with error `unsupported_transport`.

**Status (2026-12-11).** Compile-checked for ESP32; not yet run on hardware. MQTT is not switched on at
`router.agentruntime.io` yet; until it is, use the WebSocket client.

## API

Every call is in both builds unless it says "full only".

| Call | |
|---|---|
| `edge.begin(key, host = "router.agentruntime.io", port = 443, path = "/v1/edge/connect")` | Start; connects from `loop()` |
| `edge.device(key, name)` → `EdgeResource&` | Declare a device (keys match `^[a-z][a-z0-9_]{0,62}$`), or get one declared before |
| `r.command(name, inputSchema, actionClass, handler, description = nullptr, options = {})` | `actionClass`: `read_only`, `undoable` or `final` (missing = `final`); `handler(args, result)`, or `handler(pointer, args, result)` with the pointer after it; `EdgeCommandOptions` sets the delivery (see "Reliability") |
| `r.event(name, payloadSchema = {"type":"object"}, description = nullptr, options = {})` | `EdgeEventOptions` (full only): durability, fallback, overflow, max age |
| `r.state(stateSchema)`, `r.stateHistory(EdgeStateHistory::Off/Ram/Persistent)` (full only) | |
| `r.emit(event)`, `r.emit(event, fields)` → `EdgeEmit` | Record an event (works offline, after `begin()`); `.ok()`, `.name()`. Full only: a third argument, your own idempotency key |
| `r.report(fields)` | Report the current state |
| `r.onDesired(handler)` | Apply the desired state set in the cloud: `handler(desired, state)` gets only the fields to set, returns `true` when applied, may fill `state` with the device's reading; the library then reports the state (the last state with the desired fields set when `state` is left empty). Called from `loop()` after every welcome and every change, so make it idempotent |
| `edge.useProfile(Gen::kProfile)`, `edge.onCommand(resource, command, handler)`, `edge.emit(resource, event, fields)`, `edge.report(resource, fields)`, `edge.onDesired(resource, handler)` | A device described by a published profile, with the numbers from its generated header (see `profiles/`) |
| `edge.loop()` | Call often |
| `edge.idle()`, `edge.queuedCommands()` | Sleepy boards: true once the commands queued for this board (`welcome.queued`) are handled, nothing waits to be sent and every record is acknowledged |
| `edge.sleep(seconds)` | Tell the platform the board sleeps (1 s to 7 days), then close; waits up to 5 s for unacknowledged records first; reconnects after `seconds` if the board stays awake |
| Full only: `edge.useStore(store)`, `edge.useFileStore(LittleFS, "/edge")` (ESP32, Pico, ESP8266), `edge.setJournalSlots(n)`, `edge.setOutboxCapacity(ram, bytes, persistent)` | Where and how much the journal and outbox keep (before `begin()`) |
| Full only: `edge.onInterrupted(cb)` | Resolve journal-tracked commands interrupted by a restart |
| Full only: `edge.storageHealthJson()`, `edge.wipeDurableStore()`, `edge.unavailable(resource, command)` | Storage health; factory reset of the store; commands the platform cannot offer now (`welcome.unavailable`) |
| `edge.epoch()`, `edge.generation()`, `edge.boot()`, full only: `edge.outboxRam()`, `edge.outboxPersistent()`, `edge.budgetLeft()` | Diagnostics |
| Full only: `AgentRuntimeEdgeMqtt edge;` `edge.begin(key, host, port = 443, path = "/v1/edge/mqtt")` (ESP32) | The same client over MQTT (see above); `edge.transport().setKeepalive(s)`, `useTcp(true)` for `mqtts://` on port 8883 |
| `edge.ready()`, `edge.stopped()`, `edge.accepted(resource, command)`, `edge.pending(…)` (full only) | Connection and approval state |
| `edge.onStatus(cb)`, `edge.setLogger(fn)`, `edge.lastError()` | Diagnostics: `cb(EdgeStatus status, const char* detail)`, `edgeStatusName(status)` gives the text |
| Full only: `edge.beginProvisioned(provisioningKey, host, port)` (ESP32) | Use the key stored in NVS, else trade the provisioning key for one once (see above) |
| Full only: `edge.forgetStoredKey()`, `edge.hasKey()`, `edge.enrollmentPending()` | Provisioning state |
| `edge.setKey(key)`, `edge.setFirmwareVersion(fw)`, `edge.end()` | With a key store, `setKey()` also stores the key |
| `edge.setHeartbeat(seconds)`, `edge.heartbeatS()` | The board pings after this long without a frame from the platform (the platform keeps it within 30-240 s; default 120) and reconnects after another 30 s of silence. Battery boards ask for more |
| Full only: `edge.useKeyStore(store)` (before `begin(key)`), `edge.rotatesKeys()` | Automatic key rotation for a compiled-in key (see above) |
| Full only: `edge.enableOta(product, publicKeyPem, securityVersion)` (ESP32) | Signed over-the-air updates (see above); other boards: `EdgeClient::enableOta(…, platform)` with an `EdgeOtaPlatform` |
| Full only: `edge.addOtaKey(pem)`, `edge.onOta(cb, retryAfterS = 900)`, `edge.ota()` | Second trusted key; defer offers; state (`ota()->phase()`, `securityVersion()`) |
| `edge.transport().useTls(false)`, `edge.transport().setCACert(pem)` | Adapter options, ESP32, Pico and ESP8266 (plain `ws://` only for the local test server) |
| `edge.transport().setNtpServers(a, b)`, `setNtpTimeoutMs(ms)`, `clockSource()` | Pico and ESP8266 adapters: clock before TLS (`clockSourceName()` gives `ntp`, `build_time`, `already_set`) |

**Frame size.** The protocol allows frames up to 64 KB. Builds for RP2040 (Pico W, Pico 2 W) cap frames at 16 KB and
builds for ESP8266 at 8 KB to save RAM, so a capability document too large for one `hello` stops at the first `loop()`
with `InvalidCapabilities` and `lastError()` "hello frame would be over 16 KB" (or 8 KB) instead of running out of
memory. Change the cap with `-DEDGE_MAX_FRAME_BYTES=<bytes>` (at most 65536). On every board the WebSocket library
drops the connection on any incoming frame over 15 KB, so keep command arguments small.

New or changed commands after the first connection wait for an admin's approval in the Console; until then
`edge.pending("relay1", "set_relay")` is true and the platform does not send that command.

## Wokwi

`examples/RelayButton` has `diagram.json` (ESP32, relay module driving an LED, button on GPIO 4) and `wokwi.toml`.
Compile it into `examples/RelayButton/build` (the command is in `wokwi.toml`) and start the simulator from that
folder. The simulator's Wi-Fi is `Wokwi-GUEST` with no password.

## Conformance server

`conformance/` is a small Go program that plays the platform on your desk (protocol version 2) and runs the ten
checks of the compatibility checklist against any client, this library or your own:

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

`-mqtt` runs the same checklist over MQTT (MQTT over WebSocket at `ws://<your computer>:8787/v1/edge/mqtt`, client
id `ep_conformance`, password the test key), with the router's broker library. Check 3 becomes "stays connected through
MQTT keepalive" (the server sends no ping frames), refusals are CONNACK codes. Both modes report an optional check 11,
the sleep cycle: a valid `sleep` frame, then the client hangs up within 5 s (`SKIP` for clients that never sleep).

`-reliability` runs the reliability checks RC1-RC10 instead (PORTING.md, section 4): failure boundaries 3-7 of a
journal-tracked command with crashes and dropped connections, an outage beyond the outbox's capacity (`-outage`,
default an hour, 2 minutes with `-quick`), restarts with undelivered records, duplicate commands and events, session
epochs, deadlines, every `emit()` outcome, the drain close and the journal's rules. It needs the test device of
`test/host/host_client.cpp --reliability` (or a port of it) and a runner that restarts it when it exits:
`RELIABILITY=1 scripts/run-conformance.sh` (add `MQTT=1` for MQTT) does both for the host build. The edge-micropython
port runs the same checks against this server.

`-ota` runs five over-the-air update checks instead of the checklist (O1-O5): the `ota` block in `hello`, refusing an
image with a bad signature, the status sequence of a signed update served at `/v1/edge/firmware/<id>` (the first
download is cut off halfway, so the client must resume with `Range`), and after the restart `hello` with
`ota: {id, result: "booted"}` and `ota_status` `confirmed`. The image is signed with the published test key "a" of
`test/vectors/ota_vectors.json` (the `OtaRelay` example trusts it until you replace it). `OTA=1
scripts/run-conformance.sh` runs the host build that way.

## Tests

```sh
scripts/run-host-tests.sh       # protocol core on the desktop with a fake transport and a fake store (C++17)
scripts/run-conformance.sh      # the core over real sockets against the conformance server (needs Go)
RELIABILITY=1 scripts/run-conformance.sh          # RC1-RC10 (about 6 minutes with the 2-minute outage)
RELIABILITY=1 MQTT=1 scripts/run-conformance.sh   # the same over MQTT
scripts/check-needs-full.sh     # what Lite does not have fails to compile with a message (part of run-host-tests.sh)
scripts/compile-boards.sh       # compile the examples for ESP32, Pico W, Pico 2 W (Arm and RISC-V), ESP8266 with arduino-cli
scripts/compile-boards.sh "" swap   # only the examples compiled with both headers
```

`test/host/test_api.cpp` is one suite for the sketch API and runs against both builds, and `compile-boards.sh` compiles
the shared examples with both headers, changing only the `#include` line.

The core tests run three times: with the default 64 KB frame cap, the 16 KB cap of the RP2040 build and the 8 KB cap
of the ESP8266 build.
`test/host/test_reliability.cpp` covers the journal (reservation, eviction, high-water mark, retire, resolver), the
receive path (epoch, deadline, dedupe, replay protection, latest-wins), every `emit()` outcome and the write budget,
the outbox and drop reports, generation and boot, storage health, close hints and the admission lock, with a fake
clock and a fake store that fails writes on request. The
over-the-air suite (`test/host/test_ota.cpp`) runs every case of the shared manifest vectors
(`test/vectors/ota_vectors.json`, the same file as the platform and the CLI) and the whole update flow against a fake
platform; it fetches mbedTLS 3.6 into `build/third_party` the first time (the ESP32 core ships mbedTLS 3.6 in 3.x and
4.1 in 4.0; the library uses only APIs both have).

## Porting

The protocol core (`src/edge/EdgeClient.*`) is board-independent; network access goes through the small
`EdgeTransport` interface. To support another board, write an adapter; to support another language or firmware
system, port the core with identical behaviour. See [PORTING.md](PORTING.md).

## License

MIT, see [LICENSE](LICENSE).

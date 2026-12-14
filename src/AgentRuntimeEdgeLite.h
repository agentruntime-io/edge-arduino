// AgentRuntime Edge device library - the Lite build (compact protocol, small boards).
// SPDX-License-Identifier: MIT
//
// The compact binary codec over the secure WebSocket, device profiles or dynamic description, typed values, the
// device-driven heartbeat, commands, plain and desired state and acknowledged events kept in RAM. No ArduinoJson: a
// sketch that includes only this header compiles and links no JSON code (compact protocol spec 6.2). Header-only:
// #defines placed before this #include configure it (edge/lite/EdgeLiteConfig.h).
//
//   #include <AgentRuntimeEdgeLite.h>
//   #include "relay_button_profile.h"            // generated: Console -> Profiles -> Download Arduino header
//   AgentRuntimeEdgeLite edge;
//   edge.useProfile(RelayButton::kProfile);
//   edge.onCommand(RelayButton::Relay1::index, RelayButton::Relay1::SetRelay::id,
//                  [](const EdgeArgs& a, EdgeResult& r) { r.set(1, a.getBool(1)); return true; });
//   edge.begin(EDGE_KEY);                        // in loop(): edge.loop();
//
// Or describe the device in the sketch (dynamic description):
//   auto& relay = edge.device("relay1", "Living room switch");
//   relay.command("set_relay", R"({"type":"object","properties":{"on":{"type":"boolean"}}})", "undoable",
//                 [](const EdgeArgs& a, EdgeResult& r) { r.set("relay", a.getBool("on")); return true; });
//
// The full build (journal, persistent outbox, OTA, MQTT, provisioning, the JSON codec) is AgentRuntimeEdge.h.
#pragma once

#include "edge/EdgeTransport.h"
#include "edge/lite/EdgeCore.h"

#if defined(ARDUINO_ARCH_ESP32)
#include "edge/EdgeEsp32Transport.h"
typedef EdgeEsp32Transport EdgeLiteBoardTransport;
#elif defined(ARDUINO_ARCH_RP2040)
#include "edge/EdgePicoTransport.h"
typedef EdgePicoTransport EdgeLiteBoardTransport;
#elif defined(ARDUINO_ARCH_ESP8266)
#include "edge/EdgeEsp8266Transport.h"
typedef EdgeEsp8266Transport EdgeLiteBoardTransport;
#endif

#if defined(ARDUINO_ARCH_ESP32) || defined(ARDUINO_ARCH_RP2040) || defined(ARDUINO_ARCH_ESP8266)
namespace edgelite {
struct BoardTransportHolder {
  EdgeLiteBoardTransport _boardTransport;
};
}  // namespace edgelite

// EdgeLite with the board's TLS WebSocket adapter built in. The holder base is constructed first, so the transport
// exists before the core stores a reference to it.
class AgentRuntimeEdgeLite : private edgelite::BoardTransportHolder, public EdgeLite {
 public:
  AgentRuntimeEdgeLite() : EdgeLite(_boardTransport) {}
  EdgeLiteBoardTransport& transport() { return _boardTransport; }
};
#endif

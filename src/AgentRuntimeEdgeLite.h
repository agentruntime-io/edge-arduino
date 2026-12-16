// AgentRuntime Edge device library - the Lite build (compact protocol, small boards).
// SPDX-License-Identifier: MIT
//
// The same sketch API as the full build: change this #include to <AgentRuntimeEdge.h> and the sketch compiles there.
// Lite has the compact binary protocol over the secure WebSocket, device profiles or a device described in the
// sketch, commands, state and desired state, and events kept in RAM until the platform has them. It uses no
// ArduinoJson (compact protocol spec 6.2). What only the full build has (journal, persistent events, over-the-air
// updates, MQTT, provisioning, key rotation) does not compile here, with a message that says so.
//
//   #include <AgentRuntimeEdgeLite.h>
//   AgentRuntimeEdge edge;
//   auto& relay = edge.device("relay1", "Living room switch");
//   relay.command("set_relay", R"({"type":"object","properties":{"on":{"type":"boolean"}},"required":["on"]})", "undoable",
//                 [](const EdgeArgs& args, EdgeResult& result) { result.set("relay", args.getBool("on")); return true; });
//   edge.begin(EDGE_KEY);                        // in loop(): edge.loop();
//
// Or with a published profile:
//   #include "relay_button_profile.h"            // generated: Console -> Profiles -> Download Arduino header
//   edge.useProfile(RelayButton::kProfile);
//   edge.onCommand(RelayButton::Relay1::index, RelayButton::Relay1::SetRelay::id, handler);
//
// Header-only: #defines placed before this #include set its table sizes (edge/lite/EdgeLiteConfig.h).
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
inline namespace EDGE_LITE_NS {

struct EdgeBoardTransportHolder {
  EdgeLiteBoardTransport _boardTransport;
};

// EdgeClient with the board's TLS WebSocket adapter built in. The holder base is constructed first, so the transport
// exists before the client stores a reference to it.
class AgentRuntimeEdge : private EdgeBoardTransportHolder, public EdgeClient {
 public:
  AgentRuntimeEdge() : EdgeClient(_boardTransport) {}
  EdgeLiteBoardTransport& transport() { return _boardTransport; }
#if !defined(ARDUINO_ARCH_ESP32)
  // Logs from the protocol core and from the adapter (clock source, NTP fallback).
  void setLogger(void (*log)(const char* line)) {
    EdgeClient::setLogger(log);
    _boardTransport.setLogger(log);
  }
#endif
};

// MQTT is in the full build only: declaring this class stops the compiler with the message.
class AgentRuntimeEdgeMqtt : public AgentRuntimeEdge {
 public:
  template <int X = 0>
  AgentRuntimeEdgeMqtt() {
    static_assert(X != 0, EDGE_NEEDS_FULL("MQTT (AgentRuntimeEdgeMqtt)"));
  }
};

}  // inline namespace EDGE_LITE_NS
#endif

// AgentRuntime Edge device library.
// SPDX-License-Identifier: MIT
//
// Connect a board to AgentRuntime with one outbound WebSocket: workflows and agents send it commands, its events
// start workflows, and its state is kept. See README.md.
//
//   AgentRuntimeEdge edge;                    // ESP32, Pico W, Pico 2 W: TLS WebSocket adapter included
//   edge.begin(EDGE_KEY);                     // ESP32: or edge.beginProvisioned(PROVISIONING_KEY) for a batch
//   auto& relay = edge.device("relay1", "Living room switch");
//   relay.command("set_relay", schema, "undoable", handler);
//   relay.event("button_pressed");
//   relay.state(stateSchema);
//   // in loop(): edge.loop();
//
// Other boards: implement EdgeTransport (see PORTING.md) and use EdgeClient directly: EdgeClient edge(myTransport);
#pragma once

#include "edge/EdgeClient.h"
#include "edge/EdgeTransport.h"

#if defined(ARDUINO_ARCH_ESP32)
#include "edge/EdgeEsp32Provisioning.h"
#include "edge/EdgeEsp32Transport.h"

namespace EdgeProtocol {
struct Esp32TransportHolder {
  EdgeEsp32Transport _esp32Transport;
};
}  // namespace EdgeProtocol

// EdgeClient with the ESP32 adapter built in. The holder base is constructed first, so the transport exists before
// the client stores a reference to it.
class AgentRuntimeEdge : private EdgeProtocol::Esp32TransportHolder, public EdgeClient {
 public:
  AgentRuntimeEdge() : EdgeClient(_esp32Transport) {}
  EdgeEsp32Transport& transport() { return _esp32Transport; }
  // The NVS key store and the HTTPS client used by beginProvisioned(). They are created on first use, so a sketch that
  // never provisions does not link the HTTP client or Preferences (about 40 KB of flash).
  EdgeNvsKeyStore& keyStore() {
    static EdgeNvsKeyStore store;
    return store;
  }
  EdgeEsp32Http& http() {
    static EdgeEsp32Http client;
    return client;
  }

  // One firmware image for a whole batch: flash the same provisioning key (arp_…) into every board. On first boot the
  // board trades it, with its eFuse MAC as hardware id, for its own endpoint key, keeps that key in NVS and connects;
  // later boots use the stored key. Wi-Fi must be up before loop().
  bool beginProvisioned(const char* provisioningKey, const char* host = "router.agentruntime.io", uint16_t port = 443) {
    _hardwareId = edgeEsp32HardwareId();
    return EdgeClient::beginProvisioned(provisioningKey, _hardwareId.c_str(), keyStore(), http(), host, port);
  }
  using EdgeClient::beginProvisioned;

 private:
  std::string _hardwareId;
};

#elif defined(ARDUINO_ARCH_RP2040)
#include "edge/EdgePicoTransport.h"

namespace EdgeProtocol {
struct PicoTransportHolder {
  EdgePicoTransport _picoTransport;
};
}  // namespace EdgeProtocol

// EdgeClient with the Pico W / Pico 2 W adapter built in (Arduino-Pico core). The holder base is constructed first,
// so the transport exists before the client stores a reference to it.
class AgentRuntimeEdge : private EdgeProtocol::PicoTransportHolder, public EdgeClient {
 public:
  AgentRuntimeEdge() : EdgeClient(_picoTransport) {}
  EdgePicoTransport& transport() { return _picoTransport; }
  // Logs from the protocol core and from the adapter (clock source, NTP fallback).
  void setLogger(void (*log)(const char* line)) {
    EdgeClient::setLogger(log);
    _picoTransport.setLogger(log);
  }
};
#endif

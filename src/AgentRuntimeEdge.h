// AgentRuntime Edge device library.
// SPDX-License-Identifier: MIT
//
// Connect a board to AgentRuntime with one outbound WebSocket (or MQTT): workflows and agents send it commands, its
// events start workflows, and its state is kept. Protocol v2: a persistent command journal and an acknowledged event
// outbox (README, "Reliability"). See README.md.
//
//   AgentRuntimeEdge edge;                    // ESP32, Pico W, Pico 2 W, ESP8266: TLS WebSocket adapter included
//   edge.begin(EDGE_KEY);                     // ESP32: or edge.beginProvisioned(PROVISIONING_KEY) for a batch
//   auto& relay = edge.device("relay1", "Living room switch");
//   relay.command("set_relay", schema, "undoable", handler);
//   relay.event("button_pressed");
//   relay.state(stateSchema);
//   // in loop(): edge.loop();
//
// The Lite build (AgentRuntimeEdgeLite.h) has the same sketch API with fewer features and less flash: change only this
// #include.
//
// Other boards: implement EdgeTransport (see PORTING.md) and use EdgeClient directly: EdgeClient edge(myTransport);
#pragma once

#include "edge/EdgeClient.h"
#include "edge/EdgeTransport.h"

#if defined(ARDUINO_ARCH_ESP32)
#include "edge/EdgeEsp32Ota.h"
#include "edge/EdgeFileStore.h"
#include "edge/EdgeNvsStore.h"
#include "edge/EdgeEsp32MqttTransport.h"
#include "edge/EdgeEsp32Provisioning.h"
#include "edge/EdgeEsp32Transport.h"

namespace EdgeProtocol {
struct Esp32TransportHolder {
  EdgeEsp32Transport _esp32Transport;
};
// The journal and outbox stores of the ESP32 classes: NVS by default, LittleFS with useFileStore().
struct Esp32StoreHolder {
  EdgeNvsStore _nvsStore;
  EdgeFileStore* _fileStore = nullptr;
  ~Esp32StoreHolder() { delete _fileStore; }
};
}  // namespace EdgeProtocol

// EdgeClient with the ESP32 adapter built in. The holder base is constructed first, so the transport exists before
// the client stores a reference to it.
class AgentRuntimeEdge : private EdgeProtocol::Esp32TransportHolder,
                         private EdgeProtocol::Esp32StoreHolder,
                         public EdgeClient {
 public:
  AgentRuntimeEdge() : EdgeClient(_esp32Transport) { useStore(_nvsStore); }
  EdgeEsp32Transport& transport() { return _esp32Transport; }
  // Keep the journal and the persistent outbox on a mounted LittleFS instead of NVS (more slots, a larger write
  // budget): LittleFS.begin(); edge.useFileStore(LittleFS); then begin(). The library never formats the file system.
  void useFileStore(fs::FS& fs, const char* dir = "/edge") {
    if (!_fileStore) _fileStore = new EdgeFileStore(fs, dir);
    useStore(*_fileStore);
  }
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

  // Signed over-the-air updates (README, "Over-the-air updates"): the image goes into the other OTA app slot and is
  // downloaded with the same TLS settings as the WebSocket. Call in setup(), before or after begin().
  bool enableOta(const char* product, const char* publicKeyPem, uint32_t securityVersion) {
    static EdgeEsp32OtaPlatform platform;  // created on first use: sketches without OTA do not link it
    platform.useTls(_esp32Transport.tls());
    platform.setCACert(_esp32Transport.caCert());
    return EdgeClient::enableOta(product, publicKeyPem, securityVersion, platform);
  }
  using EdgeClient::enableOta;

 private:
  std::string _hardwareId;
};

namespace EdgeProtocol {
struct Esp32MqttTransportHolder {
  EdgeEsp32MqttTransport _mqttTransport;
};
}  // namespace EdgeProtocol

// The same client over MQTT (Edge Phase 4), for battery and telemetry boards: MQTT over secure WebSocket to
// wss://router.agentruntime.io/v1/edge/mqtt, with MQTT keepalive instead of ping frames. Sleepy boards: after
// begin(), wait for idle() (queued commands handled), then sleep(seconds) and deep sleep.
class AgentRuntimeEdgeMqtt : private EdgeProtocol::Esp32MqttTransportHolder,
                             private EdgeProtocol::Esp32StoreHolder,
                             public EdgeClient {
 public:
  AgentRuntimeEdgeMqtt() : EdgeClient(_mqttTransport) { useStore(_nvsStore); }
  EdgeEsp32MqttTransport& transport() { return _mqttTransport; }
  void useFileStore(fs::FS& fs, const char* dir = "/edge") {
    if (!_fileStore) _fileStore = new EdgeFileStore(fs, dir);
    useStore(*_fileStore);
  }
  bool begin(const char* key, const char* host = "router.agentruntime.io", uint16_t port = 443,
             const char* path = "/v1/edge/mqtt") {
    return EdgeClient::begin(key, host, port, path);
  }
};

#elif defined(ARDUINO_ARCH_RP2040)
#include "edge/EdgeFileStore.h"
#include "edge/EdgePicoTransport.h"

namespace EdgeProtocol {
struct PicoTransportHolder {
  EdgePicoTransport _picoTransport;
};
struct PicoStoreHolder {
  EdgeFileStore* _fileStore = nullptr;
  ~PicoStoreHolder() { delete _fileStore; }
};
}  // namespace EdgeProtocol

// EdgeClient with the Pico W / Pico 2 W adapter built in (Arduino-Pico core). The holder base is constructed first,
// so the transport exists before the client stores a reference to it.
class AgentRuntimeEdge : private EdgeProtocol::PicoTransportHolder,
                         private EdgeProtocol::PicoStoreHolder,
                         public EdgeClient {
 public:
  AgentRuntimeEdge() : EdgeClient(_picoTransport) {}
  EdgePicoTransport& transport() { return _picoTransport; }
  // The Pico W / Pico 2 W have no journal and no persistent outbox until a file system is given (pick a "Flash Size"
  // with FS in the board menu): LittleFS.begin(); edge.useFileStore(LittleFS); then begin(). Without one, commands
  // that need the journal are unavailable (unless an admin accepts a weaker guarantee) and events stay in RAM.
  void useFileStore(fs::FS& fs, const char* dir = "/edge") {
    if (!_fileStore) _fileStore = new EdgeFileStore(fs, dir);
    useStore(*_fileStore);
  }
  // Over-the-air updates are not supported on the Pico W / Pico 2 W yet: "ota" is not announced, so the platform
  // never offers an update. Kept so one sketch builds for every board.
  bool enableOta(const char*, const char*, uint32_t) { return false; }
  // Logs from the protocol core and from the adapter (clock source, NTP fallback).
  void setLogger(void (*log)(const char* line)) {
    EdgeClient::setLogger(log);
    _picoTransport.setLogger(log);
  }
};

#elif defined(ARDUINO_ARCH_ESP8266)
#include "edge/EdgeEsp8266Transport.h"
#include "edge/EdgeFileStore.h"

namespace EdgeProtocol {
struct Esp8266TransportHolder {
  EdgeEsp8266Transport _esp8266Transport;
};
struct Esp8266StoreHolder {
  EdgeFileStore* _fileStore = nullptr;
  ~Esp8266StoreHolder() { delete _fileStore; }
};
}  // namespace EdgeProtocol

// EdgeClient with the ESP8266 adapter built in (NodeMCU, Wemos D1 mini; ESP8266 Arduino core 3.1). The holder base is
// constructed first, so the transport exists before the client stores a reference to it.
class AgentRuntimeEdge : private EdgeProtocol::Esp8266TransportHolder,
                         private EdgeProtocol::Esp8266StoreHolder,
                         public EdgeClient {
 public:
  AgentRuntimeEdge() : EdgeClient(_esp8266Transport) {}
  EdgeEsp8266Transport& transport() { return _esp8266Transport; }
  // The journal and the persistent outbox need a file system: LittleFS.begin(); edge.useFileStore(LittleFS); then
  // begin() (the 4 MB boards' default Flash Size has a 2 MB FS). Without one, commands that need the journal are
  // unavailable (unless an admin accepts a weaker guarantee) and events stay in RAM.
  void useFileStore(fs::FS& fs, const char* dir = "/edge") {
    if (!_fileStore) _fileStore = new EdgeFileStore(fs, dir);
    useStore(*_fileStore);
  }
  // Over-the-air updates and MQTT are ESP32 only: "ota" is not announced, so the platform never offers an update.
  // Kept so one sketch builds for every board.
  bool enableOta(const char*, const char*, uint32_t) { return false; }
  // Logs from the protocol core and from the adapter (clock source, NTP fallback).
  void setLogger(void (*log)(const char* line)) {
    EdgeClient::setLogger(log);
    _esp8266Transport.setLogger(log);
  }
};
#endif

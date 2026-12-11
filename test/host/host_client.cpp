// The demo device (relay + button + state) on the desktop, using the real protocol core over HostWsTransport.
// It runs against the conformance server:
//   build/host_client --host 127.0.0.1 --port 8787 --key are_ep_conformance_localtest
// or, provisioning itself first (the key is kept in --key-file across runs, like NVS across boots):
//   build/host_client --provision arp_pk_conformance_localtest --hardware-id AA:BB:CC:DD:EE:01 --key-file build/edge.key
// After every welcome it reports its state and presses the button once; it applies a desired relay state; after the
// first welcome it also sends a burst of 100 events (the core lets 50 through, then 10 per second). It exits after a "revoked" close, or after
// --seconds.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <chrono>
#include <string>
#include <thread>

#include "HostHttpClient.h"
#include "HostWsTransport.h"
#include "edge/EdgeClient.h"

int main(int argc, char** argv) {
  std::string host = "127.0.0.1", key = "are_ep_conformance_localtest";
  std::string provisionKey, hardwareId = "AA:BB:CC:DD:EE:01", keyFile = "build/edge.key";
  int port = 8787, seconds = 4000;
  bool burst = true;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--host" && i + 1 < argc) host = argv[++i];
    else if (a == "--port" && i + 1 < argc) port = atoi(argv[++i]);
    else if (a == "--key" && i + 1 < argc) key = argv[++i];
    else if (a == "--seconds" && i + 1 < argc) seconds = atoi(argv[++i]);
    else if (a == "--no-burst") burst = false;
    else if (a == "--provision" && i + 1 < argc) provisionKey = argv[++i];
    else if (a == "--hardware-id" && i + 1 < argc) hardwareId = argv[++i];
    else if (a == "--key-file" && i + 1 < argc) keyFile = argv[++i];
  }

  HostWsTransport transport;
  EdgeClient edge(transport);
  edge.setFirmwareVersion("host-demo-1.0");
  edge.setLogger([](const char* line) { printf("[client] %s\n", line); });

  bool relayOn = false;
  auto& relay = edge.device("relay1", "Living room switch");
  relay.command(
      "set_relay", R"({"type":"object","properties":{"on":{"type":"boolean"}},"required":["on"],"additionalProperties":false})",
      "undoable",
      [&](JsonObject args, JsonObject result) {
        relayOn = args["on"].as<bool>();  // set, not toggle: safe to repeat
        result["relay"] = relayOn;
        printf("[client] set_relay on=%s\n", relayOn ? "true" : "false");
        return true;
      },
      "Turn the relay on or off");
  relay.event("button_pressed", R"({"type":"object","properties":{"count":{"type":"integer"}}})");
  relay.state(R"({"type":"object","properties":{"relay":{"type":"boolean"}}})");
  relay.onDesired([&](JsonObject desired, JsonObject) {
    if (desired["relay"].is<bool>()) relayOn = desired["relay"].as<bool>();  // apply; the library then reports it
    printf("[client] desired relay=%s\n", relayOn ? "true" : "false");
    return true;
  });

  int presses = 0;
  bool burstDone = !burst;
  bool welcomed = false;
  edge.onStatus([&](EdgeStatus s, const char* d) {
    printf("[client] status %s %s\n", edgeStatusName(s), d);
    if (s == EdgeStatus::Ready) welcomed = true;
  });
  HostHttpClient http;
  HostFileKeyStore store(keyFile);
  if (!provisionKey.empty()) {
    edge.beginProvisioned(provisionKey.c_str(), hardwareId.c_str(), store, http, host.c_str(), (uint16_t)port);
  } else {
    edge.begin(key.c_str(), host.c_str(), (uint16_t)port);
  }

  auto start = std::chrono::steady_clock::now();
  while (!edge.stopped()) {
    edge.loop();
    if (welcomed) {
      welcomed = false;
      JsonDocument st;
      st["relay"] = relayOn;
      relay.report(st.as<JsonVariantConst>());
      JsonDocument p;
      p["count"] = ++presses;
      relay.emit("button_pressed", p.as<JsonVariantConst>());
      if (!burstDone) {
        burstDone = true;
        int sent = 0;
        for (int i = 0; i < 100; ++i) {
          p["count"] = ++presses;
          sent += relay.emit("button_pressed", p.as<JsonVariantConst>()) ? 1 : 0;
        }
        printf("[client] burst: %d of 100 events sent, the rest refused locally (%s)\n", sent, edge.lastError());
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (std::chrono::steady_clock::now() - start > std::chrono::seconds(seconds)) break;
  }
  printf("[client] stopped: %s\n", edge.stopped() ? edge.lastError() : "time limit");
  return 0;
}

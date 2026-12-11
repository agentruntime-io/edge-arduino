// The demo device (relay + button + state) on the desktop, using the real protocol core over HostWsTransport.
// It runs against the conformance server:
//   build/host_client --host 127.0.0.1 --port 8787 --key are_ep_conformance_localtest
// or, provisioning itself first (the key is kept in --key-file across runs, like NVS across boots):
//   build/host_client --provision arp_pk_conformance_localtest --hardware-id AA:BB:CC:DD:EE:01 --key-file build/edge.key
// After every welcome it reports its state and presses the button once; it applies a desired relay state; after the
// first welcome it also sends a burst of 100 events (the core lets 50 through, then 10 per second). It exits after a "revoked" close, or after
// --seconds.
// With --ota DIR it runs the over-the-air checks instead (conformance server -ota): it trusts the published test key
// "a", keeps its "flash" and "NVS" in DIR, and on a restart builds a new client from DIR, like a board booting.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <chrono>
#include <string>
#include <thread>

#include "HostHttpClient.h"
#include "HostMqttTransport.h"
#include "HostOtaPlatform.h"
#include "HostWsTransport.h"
#include "edge/EdgeClient.h"
#include "edge/EdgeOta.h"

// The published TEST key "a" of test/vectors/ota_vectors.json (the conformance server signs with it).
static const char kTestSigningKey[] = "-----BEGIN PUBLIC KEY-----\n"
                                      "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE6J65EiIB6hMEzBRDIUSjDDYZKq1n\n"
                                      "aMMCSf1wxJR7R4jhvyibrHJ2YpWyn1R0xFH/9Yz2til98xgycuPF4rKjhA==\n"
                                      "-----END PUBLIC KEY-----\n";

// Boots from `dir` until no restart is asked for; each boot is a fresh client, like a board after esp_restart().
static int runOta(const std::string& dir, const std::string& host, int port, const std::string& key, int seconds) {
  auto start = std::chrono::steady_clock::now();
  for (int boot = 1;; ++boot) {
    HostOtaPlatform platform(dir);
    // The firmware version of the running "image": the manifest's version once an update booted it.
    std::string fw = "host-demo-1.0", rec;
    if (platform.load("pending", rec)) {
      JsonDocument d;
      if (!deserializeJson(d, rec) && platform.runningSlot() == (d["slot"] | "")) fw = d["version"] | "host-demo-1.0";
    }
    printf("[client] boot %d from slot %s, fw %s\n", boot, platform.runningSlot().c_str(), fw.c_str());
    HostWsTransport transport;
    EdgeClient edge(transport);
    edge.setFirmwareVersion(fw.c_str());
    edge.setLogger([](const char* line) { printf("[client] %s\n", line); });
    edge.onStatus([](EdgeStatus s, const char* d) { printf("[client] status %s %s\n", edgeStatusName(s), d); });
    edge.device("relay1", "Living room switch").event("button_pressed");
    if (!edge.enableOta("pump-ctl", kTestSigningKey, 1, platform)) {
      printf("[client] ota could not be enabled\n");
      return 1;
    }
    edge.begin(key.c_str(), host.c_str(), (uint16_t)port);
    while (!edge.stopped() && !platform.restartRequested) {
      edge.loop();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      if (std::chrono::steady_clock::now() - start > std::chrono::seconds(seconds)) {
        printf("[client] stopped: time limit\n");
        return 0;
      }
    }
    if (!platform.restartRequested) return 0;
    printf("[client] restarting\n");
    edge.end();
  }
}

int main(int argc, char** argv) {
  std::string host = "127.0.0.1", key = "are_ep_conformance_localtest";
  std::string provisionKey, hardwareId = "AA:BB:CC:DD:EE:01", keyFile = "build/edge.key";
  int port = 8787, seconds = 4000;
  bool burst = true;
  std::string otaDir;
  bool mqtt = false;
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
    else if (a == "--ota" && i + 1 < argc) otaDir = argv[++i];
    else if (a == "--mqtt") mqtt = true;  // MQTT over TCP (conformance server -mqtt -mqtt-tcp)
  }
  if (!otaDir.empty()) return runOta(otaDir, host, port, key, seconds);

  HostWsTransport wsTransport;
  HostMqttTransport mqttTransport;
  EdgeTransport& transport = mqtt ? static_cast<EdgeTransport&>(mqttTransport) : wsTransport;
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

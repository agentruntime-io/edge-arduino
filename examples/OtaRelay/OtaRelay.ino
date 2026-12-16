// AgentRuntime Edge: a relay that takes signed over-the-air firmware updates (ESP32).
//   command set_relay {on}   (class undoable)
//   state   {relay}
// Updates: the workspace signs each image with its own key (agentruntime firmware keygen | sign | upload); this
// firmware trusts the public key below, checks every offer (key, signature, product, target, security version, size),
// downloads the image from the router into the other app slot, checks its SHA-256, reboots into it and confirms it
// after the first welcome. A new image that does not reach the platform within 3 boots or 10 minutes is rolled back.
//
// Partitions: build with Tools > Partition Scheme > "Minimal SPIFFS (1.9MB APP with OTA/128KB SPIFFS)"
// (FQBN esp32:esp32:esp32:PartitionScheme=min_spiffs): two app slots of 1.9 MB. With protocol v2 this sketch (about
// 1.32 MB) no longer fits the default table's 1.25 MB slots (README, "Over-the-air updates"). The image you upload must be built from a sketch that calls
// enableOta() too, with setFirmwareVersion() equal to the manifest's version.
#include <WiFi.h>
#include <AgentRuntimeEdge.h>

#define WIFI_SSID "your-wifi"
#define WIFI_PASS "your-password"
#define EDGE_KEY "are_…"
#define FIRMWARE_VERSION "1.0.0"   // must equal the "version" of the signed manifest of this image
#define SECURITY_VERSION 1         // raise it when an old image must never be installed again
// The workspace's firmware signing public key (agentruntime firmware keygen writes it next to the private key).
// This one is the published TEST key "a" of the library's test vectors: replace it.
static const char SIGNING_KEY[] = R"(-----BEGIN PUBLIC KEY-----
MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE6J65EiIB6hMEzBRDIUSjDDYZKq1n
aMMCSf1wxJR7R4jhvyibrHJ2YpWyn1R0xFH/9Yz2til98xgycuPF4rKjhA==
-----END PUBLIC KEY-----
)";
// #define EDGE_TEST_SERVER "192.168.1.20"  // the conformance server on your computer (plain ws:// and http://)

const int RELAY_PIN = 26;
AgentRuntimeEdge edge;
EdgeResource* relay;
bool relayOn = false, reportedOn = true;

void setup() {
  Serial.begin(115200);
  pinMode(RELAY_PIN, OUTPUT);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.println("joining Wi-Fi " WIFI_SSID);
  while (WiFi.status() != WL_CONNECTED) delay(100);
  Serial.println("Wi-Fi connected");

  edge.setFirmwareVersion(FIRMWARE_VERSION);
  edge.setLogger([](const char* line) { Serial.printf("edge: %s\n", line); });
  edge.onStatus([](EdgeStatus s, const char* d) {
    Serial.printf("edge: %s %s (free memory %u)\n", edgeStatusName(s), d, (unsigned)ESP.getFreeHeap());
  });
#ifdef EDGE_TEST_SERVER
  edge.transport().useTls(false);  // also used for the download
#endif
  if (!edge.enableOta("pump-ctl", SIGNING_KEY, SECURITY_VERSION)) Serial.println("edge: over-the-air updates off");
  // Optional: install only while the relay is off; otherwise the platform offers the update again in 15 minutes.
  edge.onOta([](const EdgeOtaOffer& offer) {
    Serial.printf("edge: update to %s offered (%u bytes)\n", offer.version.c_str(), (unsigned)offer.size);
    return !relayOn;
  });

  relay = &edge.device("relay1", "Relay");
  relay->command("set_relay",
                 R"({"type":"object","properties":{"on":{"type":"boolean"}},"required":["on"],"additionalProperties":false})",
                 "undoable", [](const EdgeArgs& args, EdgeResult& result) {
                   relayOn = args.getBool("on");
                   digitalWrite(RELAY_PIN, relayOn ? HIGH : LOW);
                   result.set("relay", relayOn);
                   return true;
                 });
  relay->state(R"({"type":"object","properties":{"relay":{"type":"boolean"}}})");
#ifdef EDGE_TEST_SERVER
  edge.begin("are_ep_conformance_localtest", EDGE_TEST_SERVER, 8787);
#else
  edge.begin(EDGE_KEY);
#endif
}

void loop() {
  edge.loop();
  if (reportedOn != relayOn) {
    EdgeFields<24> state;
    state.set("relay", relayOn);
    if (relay->report(state)) reportedOn = relayOn;
  }
}

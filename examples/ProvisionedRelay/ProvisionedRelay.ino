// AgentRuntime Edge: one firmware image for a whole batch of boards (provisioning).
// Every board gets the same provisioning key. On first boot it trades the key, with its factory MAC as hardware id,
// for its own endpoint key, keeps that key in NVS and connects; later boots use the stored key.
//   command set_relay {on}   (class undoable)
//   state   {relay}
// Console > Devices > Provisioning > Create provisioning key shows the key once: paste it over the next line.
#include <WiFi.h>
#include <AgentRuntimeEdge.h>

#define WIFI_SSID "your-wifi"
#define WIFI_PASS "your-password"
#define PROVISIONING_KEY "arp_…"
// #define EDGE_TEST_SERVER "192.168.1.20"  // the conformance server on your computer (plain ws:// and http://)
// #define FACTORY_RESET_PIN 0              // hold at boot to forget the stored key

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

  edge.setFirmwareVersion("provisioned-relay-1.0");
  edge.onStatus([](EdgeStatus s, const char* d) {
    Serial.printf("edge: %s %s (free memory %u)\n", edgeStatusName(s), d, (unsigned)ESP.getFreeHeap());
  });
#ifdef FACTORY_RESET_PIN
  pinMode(FACTORY_RESET_PIN, INPUT_PULLUP);
  if (digitalRead(FACTORY_RESET_PIN) == LOW) {
    edge.keyStore().erase(EdgeKeyStore::Current);
    edge.keyStore().erase(EdgeKeyStore::Next);
    Serial.println("edge: stored key erased; an admin must allow re-provisioning of this board");
  }
#endif
#ifdef EDGE_TEST_SERVER
  edge.transport().useTls(false);
  edge.http().useTls(false);
  edge.beginProvisioned("arp_pk_conformance_localtest", EDGE_TEST_SERVER, 8787);
#else
  edge.beginProvisioned(PROVISIONING_KEY);
#endif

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
}

void loop() {
  edge.loop();
  if (reportedOn != relayOn) {
    EdgeFields<24> state;
    state.set("relay", relayOn);
    if (relay->report(state)) reportedOn = relayOn;
  }
}

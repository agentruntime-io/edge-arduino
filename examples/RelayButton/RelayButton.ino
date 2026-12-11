// AgentRuntime Edge demo: a relay that workflows and agents can switch, and a button whose presses start workflows.
//   command set_relay {on}   (class undoable; sets, never toggles, so a repeated command is harmless)
//   event   button_pressed   (the library gives every event a unique key)
//   state   {relay}
// Wokwi: open this folder with the Wokwi extension (wokwi.toml, diagram.json). Type b in the serial monitor to send
// a burst of 100 events (they wait in the outbox and go out at 50 at once, then 10 per second) for the conformance test.
#include <WiFi.h>
#include <AgentRuntimeEdge.h>

#define WIFI_SSID "Wokwi-GUEST"
#define WIFI_PASS ""
// Console > Devices > Add endpoint shows this line once, with your key: paste it over the next line.
#define EDGE_KEY "are_…"
// #define EDGE_TEST_SERVER "host.wokwi.internal"  // use the conformance server on your computer instead

const int RELAY_PIN = 26, BUTTON_PIN = 4;
AgentRuntimeEdge edge;
EdgeResource* relay;
bool relayOn = false, reportedOn = true;

void setup() {
  Serial.begin(115200);
  pinMode(RELAY_PIN, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  while (WiFi.status() != WL_CONNECTED) delay(100);

#ifdef EDGE_TEST_SERVER
  edge.transport().useTls(false);
  edge.begin("are_ep_conformance_localtest", EDGE_TEST_SERVER, 8787);
#else
  edge.begin(EDGE_KEY);
#endif
  edge.setFirmwareVersion("relay-button-1.0");
  edge.onStatus([](EdgeStatus s, const char* d) { Serial.printf("edge: %s %s\n", edgeStatusName(s), d); });
  relay = &edge.device("relay1", "Living room switch");
  relay->command("set_relay",
                 R"({"type":"object","properties":{"on":{"type":"boolean"}},"required":["on"],"additionalProperties":false})",
                 "undoable", [](JsonObject args, JsonObject result) {
                   relayOn = args["on"];
                   digitalWrite(RELAY_PIN, relayOn ? HIGH : LOW);
                   result["relay"] = relayOn;
                   return true;
                 });
  relay->event("button_pressed");
  relay->state(R"({"type":"object","properties":{"relay":{"type":"boolean"}}})");
}

void loop() {
  edge.loop();
  static int last = HIGH, presses = 0;
  int now = digitalRead(BUTTON_PIN);
  if (last == HIGH && now == LOW) {
    JsonDocument p;
    p["count"] = ++presses;
    relay->emit("button_pressed", p);
  }
  last = now;
  if (reportedOn != relayOn) {
    JsonDocument s;
    s["relay"] = reportedOn = relayOn;
    relay->report(s);
  }
  if (Serial.read() == 'b')
    for (int i = 0; i < 100; ++i) relay->emit("button_pressed");
  delay(20);  // also debounces the button
}

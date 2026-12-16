// AgentRuntime Edge demo: a relay that workflows and agents can switch, and a button whose presses start workflows.
// The device describes itself in the sketch. Runs on ESP32, ESP8266 (NodeMCU) and Raspberry Pi Pico W / Pico 2 W.
//   command set_relay {on}           (class undoable; sets, never toggles, so a repeated command is harmless)
//   event   button_pressed {count}   (the library gives every event a unique key)
//   state   {relay}
// Wiring: relay input on RELAY_PIN, push button from BUTTON_PIN to GND.
// Wokwi (ESP32): open this folder with the Wokwi extension (wokwi.toml, diagram.json). Type b in the serial monitor to
// send a burst of 100 events for the conformance test.
#if defined(ARDUINO_ARCH_ESP8266)
#include <ESP8266WiFi.h>
#else
#include <WiFi.h>
#endif
// The full build. For the smaller Lite build change only this line to <AgentRuntimeEdgeLite.h>.
#include <AgentRuntimeEdge.h>

#ifndef WIFI_SSID
// Your Wi-Fi's name and password (2.4 GHz). Wokwi-GUEST is the network of the Wokwi simulator.
#define WIFI_SSID "Wokwi-GUEST"
#define WIFI_PASS ""
#endif
#ifndef EDGE_KEY
// Console > Devices > Add endpoint shows this line once, with your key: paste it over the next line.
#define EDGE_KEY "are_…"
#endif
// #define EDGE_TEST_SERVER "host.wokwi.internal"  // use the conformance server on your computer instead

#if defined(ARDUINO_ARCH_ESP8266)
const int RELAY_PIN = D1, BUTTON_PIN = D2;
#elif defined(ARDUINO_ARCH_RP2040)
const int RELAY_PIN = 15, BUTTON_PIN = 14;
#else
const int RELAY_PIN = 26, BUTTON_PIN = 4;
#endif

unsigned freeMemory() {
#if defined(ARDUINO_ARCH_RP2040)
  return rp2040.getFreeHeap();
#else
  return ESP.getFreeHeap();
#endif
}

AgentRuntimeEdge edge;
EdgeResource* relay;
bool relayOn = false, reportedOn = true;

bool setRelay(const EdgeArgs& args, EdgeResult& result) {
  relayOn = args.getBool("on");
  digitalWrite(RELAY_PIN, relayOn ? HIGH : LOW);
  result.set("relay", relayOn);
  return true;
}

void setup() {
  Serial.begin(115200);
  pinMode(RELAY_PIN, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.println("joining Wi-Fi " WIFI_SSID);
  while (WiFi.status() != WL_CONNECTED) delay(100);
  Serial.println("Wi-Fi connected");

  relay = &edge.device("relay1", "Living room switch");
  relay->command("set_relay",
                 R"({"type":"object","properties":{"on":{"type":"boolean"}},"required":["on"],"additionalProperties":false})",
                 "undoable", setRelay);
  relay->event("button_pressed", R"({"type":"object","properties":{"count":{"type":"integer"}}})");
  relay->state(R"({"type":"object","properties":{"relay":{"type":"boolean"}}})");
  edge.setFirmwareVersion("relay-button-1.0");
  // "edge: ready" means the device is online. Other states say why not, for example "edge: unauthorized 401": wrong key.
  edge.onStatus([](EdgeStatus s, const char* detail) {
    Serial.printf("edge: %s %s (free memory %u)\n", edgeStatusName(s), detail, freeMemory());
  });
#ifdef EDGE_TEST_SERVER
  edge.transport().useTls(false);
  edge.begin("are_ep_conformance_localtest", EDGE_TEST_SERVER, 8787);
#else
  edge.begin(EDGE_KEY);
#endif
}

void loop() {
  edge.loop();
  static int last = HIGH, presses = 0;
  int now = digitalRead(BUTTON_PIN);
  if (last == HIGH && now == LOW) {
    EdgeFields<24> payload;
    payload.set("count", ++presses);
    relay->emit("button_pressed", payload);
  }
  last = now;
  if (reportedOn != relayOn) {
    EdgeFields<24> state;
    state.set("relay", reportedOn = relayOn);
    relay->report(state);
  }
  if (Serial.read() == 'b')
    for (int i = 0; i < 100; ++i) relay->emit("button_pressed");
  delay(20);  // also debounces the button
}

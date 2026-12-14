// AgentRuntime Edge Lite demo, dynamic mode: the device describes its relay and button in the sketch, as the full
// build does, but on the compact binary protocol and without ArduinoJson. Field names travel as text keys; the
// platform builds a draft profile from the description ("Save as profile" in the Console turns it into profile mode).
// Runs on ESP32, ESP8266 (NodeMCU) and Raspberry Pi Pico W / Pico 2 W.
#if defined(ARDUINO_ARCH_ESP8266)
#include <ESP8266WiFi.h>
#else
#include <WiFi.h>
#endif
#include <AgentRuntimeEdgeLite.h>

#ifndef WIFI_SSID
#define WIFI_SSID "your-wifi"
#define WIFI_PASS "your-password"
#endif
#ifndef EDGE_KEY
#define EDGE_KEY "are_…"  // Console > Devices > Add endpoint
#endif

#if defined(ARDUINO_ARCH_ESP8266)
const int RELAY_PIN = D1, BUTTON_PIN = D2;
#elif defined(ARDUINO_ARCH_RP2040)
const int RELAY_PIN = 15, BUTTON_PIN = 14;
#else
const int RELAY_PIN = 26, BUTTON_PIN = 4;
#endif

AgentRuntimeEdgeLite edge;
EdgeLiteResource* relay;
bool relayOn = false, reportedOn = true;

void setup() {
  Serial.begin(115200);
  pinMode(RELAY_PIN, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  while (WiFi.status() != WL_CONNECTED) delay(100);

  relay = &edge.device("relay1", "Living room switch");
  relay->command("set_relay",
                 R"({"type":"object","properties":{"on":{"type":"boolean"}},"required":["on"],"additionalProperties":false})",
                 "undoable", [](const EdgeArgs& args, EdgeResult& result) {
                   relayOn = args.getBool("on");
                   digitalWrite(RELAY_PIN, relayOn ? HIGH : LOW);
                   result.set("relay", relayOn);
                   return true;
                 });
  relay->event("button_pressed", R"({"type":"object","properties":{"count":{"type":"integer"}}})");
  relay->state(R"({"type":"object","properties":{"relay":{"type":"boolean"}}})");
  edge.setFirmwareVersion("lite-dynamic-relay-1.0");
  edge.begin(EDGE_KEY);
}

void loop() {
  edge.loop();
  static int last = HIGH, presses = 0;
  int now = digitalRead(BUTTON_PIN);
  if (last == HIGH && now == LOW) {
    EdgeFields<24> p;
    p.set("count", ++presses);
    relay->emit("button_pressed", p);
  }
  last = now;
  if (reportedOn != relayOn) {
    EdgeFields<24> s;
    s.set("relay", reportedOn = relayOn);
    relay->report(s);
  }
  delay(20);
}

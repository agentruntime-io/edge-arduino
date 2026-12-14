// AgentRuntime Edge Lite demo, profile mode: the relay and button of RelayButton on the compact binary protocol, with
// no ArduinoJson in the build. Runs on ESP32, ESP8266 (NodeMCU) and Raspberry Pi Pico W / Pico 2 W.
//   command set_relay {on}   (class undoable; sets, never toggles, so a repeated command is harmless)
//   event   button_pressed {count}
//   state   {relay}
// relay_button_profile.h is generated from profile.json (platform profile 1, "platform.relay_button"): Console >
// Devices > Profiles > Download Arduino header, or `agentruntime edge profile code platform.relay_button@1 --lang
// arduino`. The device sends only the profile's number, version and an 8-byte hash in hello; the platform has the rest.
// Wiring: relay input on RELAY_PIN, push button from BUTTON_PIN to GND.
#if defined(ARDUINO_ARCH_ESP8266)
#include <ESP8266WiFi.h>
#else
#include <WiFi.h>
#endif
#include <AgentRuntimeEdgeLite.h>

#include "relay_button_profile.h"

#ifndef WIFI_SSID
#define WIFI_SSID "your-wifi"
#define WIFI_PASS "your-password"
#endif
#ifndef EDGE_KEY
// Console > Devices > Add endpoint shows this line once, with your key: paste it over the next line.
#define EDGE_KEY "are_…"
#endif
// #define EDGE_TEST_SERVER "192.168.1.10"  // the conformance server on your computer (plain ws:// on port 8787)

#if defined(ARDUINO_ARCH_ESP8266)
const int RELAY_PIN = D1, BUTTON_PIN = D2;
#elif defined(ARDUINO_ARCH_RP2040)
const int RELAY_PIN = 15, BUTTON_PIN = 14;
#else
const int RELAY_PIN = 26, BUTTON_PIN = 4;
#endif

namespace P = RelayButton::Relay1;
AgentRuntimeEdgeLite edge;
bool relayOn = false, reportedOn = true;

bool setRelay(const EdgeArgs& args, EdgeResult& result) {
  relayOn = args.getBool(P::SetRelay::On);
  digitalWrite(RELAY_PIN, relayOn ? HIGH : LOW);
  result.set(P::SetRelay::Result::Relay, relayOn);
  return true;
}

void setup() {
  Serial.begin(115200);
  pinMode(RELAY_PIN, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  while (WiFi.status() != WL_CONNECTED) delay(100);

  edge.useProfile(RelayButton::kProfile);
  edge.onCommand(P::index, P::SetRelay::id, setRelay);
  edge.setFirmwareVersion("lite-relay-button-1.0");
  edge.onStatus([](EdgeLiteStatus s, uint8_t code) { Serial.printf("edge: status %u code %u\n", (unsigned)s, code); });
#ifdef EDGE_TEST_SERVER
  edge.transport().useTls(false);
  edge.begin("are_ep_conformance_localtest", EDGE_TEST_SERVER, 8787);
#else
  edge.begin(EDGE_KEY);
#endif
}

void loop() {
  edge.loop();
  static int last = HIGH;
  static uint16_t presses = 0;
  int now = digitalRead(BUTTON_PIN);
  if (last == HIGH && now == LOW) {
    EdgeFields<8> p;
    p.set(P::ButtonPressed::Count, ++presses);
    edge.emit(P::index, P::ButtonPressed::id, p);
  }
  last = now;
  if (reportedOn != relayOn) {
    EdgeFields<8> s;
    s.set(P::State::Relay, reportedOn = relayOn);
    edge.report(P::index, s);
  }
#if defined(ARDUINO_ARCH_ESP8266)
  if (Serial.read() == 'h') Serial.printf("edge: free heap %u, largest block %u\n", ESP.getFreeHeap(), ESP.getMaxFreeBlockSize());
#endif
  delay(20);  // also debounces the button
}

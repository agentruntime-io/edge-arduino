// AgentRuntime Edge demo for ESP8266 boards (LoLin / Amica NodeMCU, Wemos D1 mini; ESP8266 Arduino core 3.1): a
// relay that workflows and agents can switch, and a button whose presses start workflows.
//   command set_relay {on}   (class undoable; sets, never toggles, so a repeated command is harmless)
//   event   button_pressed   (persistent: kept on LittleFS until the platform acknowledges it)
//   state   {relay}
// Wiring (NodeMCU pin names): relay module input on D1 (GPIO5), push button from D2 (GPIO4) to GND. The blue LED on
// the ESP-12 module (D4, GPIO2, lit when LOW) mirrors the relay. Keep D3, D4 and D8 free of buttons and relays: the
// chip reads them at boot.
// Board: Tools > Board > "NodeMCU 1.0 (ESP-12E Module)" (esp8266:esp8266:nodemcuv2), the default Flash Size
// "4MB (FS:2MB OTA:~1019KB)": the sketch keeps the command journal and persistent events on that LittleFS.
// Type b in the serial monitor to send a burst of 100 events (they wait in the outbox and go out at 50 at once, then
// 10 per second) for the conformance test; h prints the free heap.
#include <ESP8266WiFi.h>
#include <LittleFS.h>
#include <AgentRuntimeEdge.h>

// These may also come from a header given to the compiler (arduino-cli --build-property
// "compiler.cpp.extra_flags=-include /path/to/secrets.h"), so the key stays out of the sketch.
#ifndef WIFI_SSID
#define WIFI_SSID "your-wifi"
#define WIFI_PASS "your-password"
#endif
#ifndef EDGE_KEY
// Console > Devices > Add endpoint shows this line once, with your key: paste it over the next line.
#define EDGE_KEY "are_…"
#endif
// #define EDGE_TEST_SERVER "192.168.1.10"  // the conformance server on your computer (plain ws:// on port 8787)

const int RELAY_PIN = D1, BUTTON_PIN = D2, LED_PIN = LED_BUILTIN;  // LED_BUILTIN is D4 on the NodeMCU
AgentRuntimeEdge edge;
EdgeResource* relay;
bool relayOn = false, reportedOn = true;
uint32_t connectingAt = 0;

void printHeap(const char* when) {
  Serial.printf("edge: %s: free heap %u bytes, largest block %u, fragmentation %u%%\n", when, ESP.getFreeHeap(),
                ESP.getMaxFreeBlockSize(), ESP.getHeapFragmentation());
}

// Wi-Fi is the sketch's job: join at start, and rejoin (at most every 10 s) when the access point goes away.
void keepWifi() {
  static uint32_t lastTry = 0;
  if (WiFi.status() == WL_CONNECTED) return;
  if (lastTry && millis() - lastTry < 10000) return;
  lastTry = millis();
  Serial.println("wifi: connecting");
  WiFi.disconnect();
  WiFi.begin(WIFI_SSID, WIFI_PASS);
}

void setup() {
  Serial.begin(115200);
  Serial.println();
  pinMode(RELAY_PIN, OUTPUT);
  digitalWrite(RELAY_PIN, LOW);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, HIGH);  // off
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  WiFi.mode(WIFI_STA);
  WiFi.persistent(false);  // do not rewrite the credentials to flash on every begin()
  keepWifi();
  while (WiFi.status() != WL_CONNECTED) delay(100);
  Serial.printf("wifi: connected, %s\n", WiFi.localIP().toString().c_str());

  edge.setLogger([](const char* line) { Serial.println(line); });
  if (LittleFS.begin()) edge.useFileStore(LittleFS);  // formats an empty FS partition on first use
#ifdef EDGE_TEST_SERVER
  edge.transport().useTls(false);
  edge.begin("are_ep_conformance_localtest", EDGE_TEST_SERVER, 8787);
#else
  edge.begin(EDGE_KEY);
#endif
  edge.setFirmwareVersion("esp8266-relay-button-1.0");
  edge.onStatus([](EdgeStatus s, const char* d) {
    Serial.printf("edge: %s %s\n", edgeStatusName(s), d);
    if (s == EdgeStatus::Connecting) connectingAt = millis();
    if (s == EdgeStatus::Connected)
      Serial.printf("edge: handshake %lu ms, clock %s\n", (unsigned long)(millis() - connectingAt),
                    EdgeEsp8266Transport::clockSourceName(edge.transport().clockSource()));
    if (s == EdgeStatus::Ready) printHeap("connected");
  });
  relay = &edge.device("relay1", "Living room switch");
  relay->command("set_relay",
                 R"({"type":"object","properties":{"on":{"type":"boolean"}},"required":["on"],"additionalProperties":false})",
                 "undoable", [](const EdgeArgs& args, EdgeResult& result) {
                   relayOn = args.getBool("on");
                   digitalWrite(RELAY_PIN, relayOn ? HIGH : LOW);
                   digitalWrite(LED_PIN, relayOn ? LOW : HIGH);
                   result.set("relay", relayOn);
                   return true;
                 });
  EdgeEventOptions persistent;
  persistent.durability = EdgeDurability::Persistent;
  persistent.fallbackRam = true;  // budget spent or no file system: keep it in RAM instead
  relay->event("button_pressed", nullptr, nullptr, persistent);
  relay->state(R"({"type":"object","properties":{"relay":{"type":"boolean"}}})");
  printHeap("setup done");
}

void loop() {
  keepWifi();
  edge.loop();  // a dropped connection (Wi-Fi gone) reconnects with backoff on its own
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
  int c = Serial.read();
  if (c == 'b')
    for (int i = 0; i < 100; ++i) relay->emit("button_pressed");
  if (c == 'h') printHeap("now");
  delay(20);  // also debounces the button
}

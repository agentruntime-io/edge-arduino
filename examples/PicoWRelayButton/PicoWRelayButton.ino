// AgentRuntime Edge demo for the Raspberry Pi Pico W and Pico 2 W (Arduino-Pico core): a relay that workflows and
// agents can switch, and a button whose presses start workflows.
//   command set_relay {on}   (class undoable; sets, never toggles, so a repeated command is harmless)
//   event   button_pressed   (the library gives every event a unique key)
//   state   {relay}
// Wiring: relay module input on GP15 (the on-board LED mirrors it), push button from GP14 to GND.
// Type b in the serial monitor to send a burst of 100 events (they wait in the outbox and go out at 50 at once, then
// 10 per second) for the conformance test. Call edge.loop() from one core only (this sketch uses core 0's loop()).
// Journal and persistent events: pick a Tools > Flash Size with FS (for example "2MB (Sketch: 1MB, FS: 1MB)"); the
// sketch then keeps them on LittleFS. With "no FS" the board runs without them (README, "Reliability").
#include <LittleFS.h>
#include <WiFi.h>
#include <AgentRuntimeEdge.h>

#define WIFI_SSID "your-wifi"
#define WIFI_PASS "your-password"
// Console > Devices > Add endpoint shows this line once, with your key: paste it over the next line.
#define EDGE_KEY "are_…"
// #define EDGE_TEST_SERVER "192.168.1.10"  // the conformance server on your computer (plain ws:// on port 8787)

const int RELAY_PIN = 15, BUTTON_PIN = 14;
AgentRuntimeEdge edge;
EdgeResource* relay;
bool relayOn = false, reportedOn = true;
uint32_t connectingAt = 0;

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
  pinMode(RELAY_PIN, OUTPUT);
  pinMode(LED_BUILTIN, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  WiFi.mode(WIFI_STA);
  keepWifi();
  while (WiFi.status() != WL_CONNECTED) delay(100);
  Serial.printf("wifi: connected, %s\n", WiFi.localIP().toString().c_str());

  edge.setLogger([](const char* line) { Serial.println(line); });
  if (LittleFS.begin()) edge.useFileStore(LittleFS);  // the board menu's FS partition, if there is one
#ifdef EDGE_TEST_SERVER
  edge.transport().useTls(false);
  edge.begin("are_ep_conformance_localtest", EDGE_TEST_SERVER, 8787);
#else
  edge.begin(EDGE_KEY);
#endif
  edge.setFirmwareVersion("pico-relay-button-1.0");
  edge.onStatus([](EdgeStatus s, const char* d) {
    Serial.printf("edge: %s %s\n", edgeStatusName(s), d);
    if (s == EdgeStatus::Connecting) connectingAt = millis();
    if (s == EdgeStatus::Connected)
      Serial.printf("edge: handshake %lu ms, clock %s\n", (unsigned long)(millis() - connectingAt),
                    EdgePicoTransport::clockSourceName(edge.transport().clockSource()));
    if (s == EdgeStatus::Ready) Serial.printf("edge: free heap %d bytes\n", rp2040.getFreeHeap());
  });
  relay = &edge.device("relay1", "Living room switch");
  relay->command("set_relay",
                 R"({"type":"object","properties":{"on":{"type":"boolean"}},"required":["on"],"additionalProperties":false})",
                 "undoable", [](JsonObject args, JsonObject result) {
                   relayOn = args["on"];
                   digitalWrite(RELAY_PIN, relayOn ? HIGH : LOW);
                   digitalWrite(LED_BUILTIN, relayOn ? HIGH : LOW);
                   result["relay"] = relayOn;
                   return true;
                 });
  relay->event("button_pressed");
  relay->state(R"({"type":"object","properties":{"relay":{"type":"boolean"}}})");
}

void loop() {
  keepWifi();
  edge.loop();  // a dropped connection (Wi-Fi gone) reconnects with backoff on its own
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

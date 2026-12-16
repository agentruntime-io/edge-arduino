// AgentRuntime Edge over MQTT: a battery sensor that wakes, reports, takes the commands queued while it slept, says
// how long it sleeps, and deep-sleeps (Edge Phase 4).
//   command set_interval {minutes}   (class undoable; how long to sleep between readings)
//   event   reading                  ({celsius})
//   state   {celsius, interval_min}
// Callers that want a command to reach a sleeping board pass queue_for_s to device_command; the router sends it on
// the next wake and the board handles it before sleeping again (welcome.queued, idle()).
#include <WiFi.h>
#include <AgentRuntimeEdge.h>

#define WIFI_SSID "your-wifi"
#define WIFI_PASS "your-password"
// Console > Devices > Add endpoint shows this line once, with your key: paste it over the next line.
#define EDGE_KEY "are_…"

RTC_DATA_ATTR uint32_t intervalMin = 15;  // kept across deep sleep
AgentRuntimeEdgeMqtt edge;
EdgeResource* sensor;
bool reported = false;
uint32_t awakeSince = 0;

float readCelsius() { return temperatureRead(); }  // the chip's own sensor; use your probe here

void setup() {
  Serial.begin(115200);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.println("joining Wi-Fi " WIFI_SSID);
  while (WiFi.status() != WL_CONNECTED) delay(100);
  Serial.println("Wi-Fi connected");

  edge.begin(EDGE_KEY);
  edge.setFirmwareVersion("mqtt-sleepy-sensor-1.0");
  edge.onStatus([](EdgeStatus s, const char* d) {
    Serial.printf("edge: %s %s (free memory %u)\n", edgeStatusName(s), d, (unsigned)ESP.getFreeHeap());
  });
  sensor = &edge.device("sensor1", "Garden thermometer");
  sensor->command("set_interval",
                  R"({"type":"object","properties":{"minutes":{"type":"integer","minimum":1,"maximum":1440}},"required":["minutes"]})",
                  "undoable", [](const EdgeArgs& args, EdgeResult& result) {
                    intervalMin = (uint32_t)args.getUint("minutes");
                    result.set("interval_min", intervalMin);
                    return true;
                  });
  sensor->event("reading", R"({"type":"object","properties":{"celsius":{"type":"number"}}})");
  sensor->state(R"({"type":"object","properties":{"celsius":{"type":"number"},"interval_min":{"type":"integer"}}})");
  awakeSince = millis();
}

void loop() {
  edge.loop();
  if (edge.ready() && !reported) {
    float celsius = readCelsius();
    EdgeFields<24> reading;
    reading.set("celsius", celsius);
    sensor->emit("reading", reading);
    EdgeFields<48> state;
    state.set("celsius", celsius);
    state.set("interval_min", intervalMin);
    sensor->report(state);
    reported = true;
  }
  // Sleep once the reading is out and every queued command is handled, or after 60 s awake whatever happened.
  bool done = reported && edge.idle();
  if (done || millis() - awakeSince > 60000) {
    if (edge.ready()) edge.sleep(intervalMin * 60);
    esp_sleep_enable_timer_wakeup((uint64_t)intervalMin * 60 * 1000000ULL);
    esp_deep_sleep_start();
  }
}

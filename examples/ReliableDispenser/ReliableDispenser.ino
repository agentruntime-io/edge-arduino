// AgentRuntime Edge reliability demo for the ESP32 (protocol v2): a dispenser whose "dispense" command must never run
// twice, and a door whose openings must never be lost.
//   command dispense {}      class final, delivery confirmed: tracked in the persistent command journal. A repeated
//                            command is answered from the journal; after a power cut mid-dispense the platform reads
//                            "interrupted" (uncertain) unless onInterrupted() can tell what happened.
//   command set_speed {rpm}  class undoable, delivery desired_state: only the newest request matters.
//   event   door_opened      durability persistent: kept in NVS until the platform acknowledges it, also across a
//                            restart or an outage. emit() says what became of each event.
//   event   temperature      durability ram, 10 minute max age: kept in RAM, dropped (and reported) when stale.
// Wiring: dispenser motor driver on GPIO 26, a hall sensor counting dispensed items on GPIO 27 (its count survives a
// reboot in RTC memory here; a real build would use the hardware's own counter), door switch from GPIO 14 to GND.
#include <WiFi.h>
#include <AgentRuntimeEdge.h>

#define WIFI_SSID "your-wifi"
#define WIFI_PASS "your-password"
#define EDGE_KEY "are_…"

const int MOTOR_PIN = 26, DOOR_PIN = 14;
AgentRuntimeEdge edge;
EdgeResource* dispenser;
RTC_DATA_ATTR uint32_t itemsDispensed = 0;  // what the sensor counted, kept across a reboot
int rpm = 0;

bool dispenseOne() {
  uint32_t before = itemsDispensed;
  digitalWrite(MOTOR_PIN, HIGH);
  delay(400);  // a real build waits for the hall sensor
  digitalWrite(MOTOR_PIN, LOW);
  itemsDispensed = before + 1;
  return true;
}

void setup() {
  Serial.begin(115200);
  pinMode(MOTOR_PIN, OUTPUT);
  pinMode(DOOR_PIN, INPUT_PULLUP);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.println("joining Wi-Fi " WIFI_SSID);
  while (WiFi.status() != WL_CONNECTED) delay(100);
  Serial.println("Wi-Fi connected");

  edge.setLogger([](const char* line) { Serial.println(line); });
  edge.onStatus([](EdgeStatus s, const char* detail) {
    Serial.printf("edge: %s %s (free memory %u)\n", edgeStatusName(s), detail, (unsigned)ESP.getFreeHeap());
  });
  edge.setFirmwareVersion("reliable-dispenser-1.0");
  // The journal and the persistent outbox use NVS by default. For more slots and a larger flash write budget, mount
  // LittleFS and call edge.useFileStore(LittleFS) here.
  dispenser = &edge.device("dispenser", "Snack dispenser");
  EdgeCommandOptions confirmed;
  confirmed.delivery = "confirmed";  // the default for class final; written out to show it
  confirmed.maxTriggerAgeS = 120;    // refused when the workflow's trigger event is older than 2 minutes
  dispenser->command("dispense", R"({"type":"object","additionalProperties":false})", "final",
                     [](const EdgeArgs&, EdgeResult& result) {
                       if (!dispenseOne()) {
                         result.fail("jammed");
                         return false;
                       }
                       result.set("items_total", itemsDispensed);
                       return true;
                     },
                     "Dispense one item", confirmed);
  EdgeCommandOptions latest;
  latest.delivery = "desired_state";
  dispenser->command("set_speed",
                     R"({"type":"object","properties":{"rpm":{"type":"integer","minimum":0,"maximum":3000}},"required":["rpm"]})",
                     "undoable",
                     [](const EdgeArgs& args, EdgeResult& result) {
                       rpm = (int)args.getInt("rpm");
                       result.set("rpm", rpm);
                       return true;
                     },
                     "Set the motor speed", latest);
  EdgeEventOptions persistent;
  persistent.durability = EdgeDurability::Persistent;
  dispenser->event("door_opened", nullptr, "The service door opened", persistent);
  EdgeEventOptions recent;
  recent.maxAgeS = 600;
  dispenser->event("temperature", R"({"type":"object","properties":{"c":{"type":"number"}}})", nullptr, recent);

  // After a reboot in the middle of a dispense the journal holds an interrupted entry. Compare the sensor count with
  // what the command saw: here a count that moved means the item went out.
  static uint32_t countAtBoot = itemsDispensed;
  edge.onInterrupted([](const EdgeInterrupted& in, EdgeResult& result) {
    if (strcmp(in.command, "dispense") != 0) return EdgeVerdict::Unknown;
    if (itemsDispensed > countAtBoot) {
      result.set("resolved_by", "hall_sensor");
      return EdgeVerdict::Done;
    }
    return EdgeVerdict::Unknown;  // cannot tell: the platform keeps it "interrupted" for a person to check
  });
  edge.begin(EDGE_KEY);
}

void loop() {
  edge.loop();
  static int lastDoor = HIGH;
  int door = digitalRead(DOOR_PIN);
  if (lastDoor == HIGH && door == LOW) {
    EdgeEmit e = dispenser->emit("door_opened");
    if (!e.ok()) Serial.printf("door event not kept: %s\n", e.name());  // rejected_budget, storage_failed, ...
  }
  lastDoor = door;
  static uint32_t lastTemp = 0;
  if (millis() - lastTemp > 60000) {
    lastTemp = millis();
    EdgeFields<16> t;
    t.set("c", temperatureRead());
    dispenser->emit("temperature", t);  // offline: kept in RAM, dropped with a report after 10 minutes
  }
  delay(20);
}

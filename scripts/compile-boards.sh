#!/usr/bin/env bash
# Compiles the example sketches for every supported board with arduino-cli and prints flash and static RAM use.
#   scripts/compile-boards.sh                      # all boards
#   scripts/compile-boards.sh rpipicow             # boards whose FQBN contains this text (esp8266: the NodeMCU)
#   ARDUINO_CLI_CONFIG=path/to/arduino-cli.yaml scripts/compile-boards.sh
# Needs the cores (esp32:esp32 4.0.0, rp2040:rp2040 6.5.0, esp8266:esp8266 3.1.2) and the libraries ArduinoJson 7 and WebSockets 2.7.2
# installed. Builds run one at a time.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CLI=(arduino-cli)
[ -n "${ARDUINO_CLI_CONFIG:-}" ] && CLI+=(--config-file "$ARDUINO_CLI_CONFIG")
FILTER="${1:-}"

# FQBN | sketch. ESP32 full builds use the "Minimal SPIFFS" partition (1.9 MB app): the full build with TLS, JSON and
# the journal is ~1.26 MB and leaves under 4% of the default 1.25 MB app partition (and does not fit it on the C3).
# RelayButton also builds once on the default partition, as a canary. Lite sketches (examples/Lite*) must link no
# ArduinoJson: the check below fails the build if the map or the library list names it.
BOARDS=(
  "esp32:esp32:esp32|examples/RelayButton"
  "esp32:esp32:esp32:PartitionScheme=min_spiffs|examples/RelayButton"
  "esp32:esp32:esp32:PartitionScheme=min_spiffs|examples/ProvisionedRelay"
  "esp32:esp32:esp32:PartitionScheme=min_spiffs|examples/MqttSleepySensor"
  "esp32:esp32:esp32:PartitionScheme=min_spiffs|examples/OtaRelay"
  "esp32:esp32:esp32:PartitionScheme=min_spiffs|examples/ReliableDispenser"
  "esp32:esp32:esp32c3:PartitionScheme=min_spiffs|examples/RelayButton"
  "rp2040:rp2040:rpipicow|examples/PicoWRelayButton"
  "rp2040:rp2040:rpipico2w|examples/PicoWRelayButton"
  "rp2040:rp2040:rpipico2w:arch=riscv|examples/PicoWRelayButton"
  "esp8266:esp8266:nodemcuv2|examples/ESP8266RelayButton"
  "esp32:esp32:esp32|examples/LiteRelayButton"
  "esp32:esp32:esp32|examples/LiteDynamicRelay"
  "esp32:esp32:esp32c3|examples/LiteRelayButton"
  "rp2040:rp2040:rpipicow|examples/LiteRelayButton"
  "esp8266:esp8266:nodemcuv2|examples/LiteRelayButton"
  "esp8266:esp8266:nodemcuv2|examples/LiteDynamicRelay"
)

# A Lite build must contain no ArduinoJson code (compact protocol spec 6.2): not in the libraries the builder used,
# and no ArduinoJson symbol or object in the linker map.
check_no_json() {
  local out="$1" log="$1/compile.log" map  # libraries/ in the build path holds one folder per library compiled
  map="$(ls "$out"/*.map 2>/dev/null | head -1)"
  if ls -d "$out"/libraries/ArduinoJson* >/dev/null 2>&1 || grep -qi "ArduinoJson" <(sed -n '/^Used librar/,$p' "$log"); then
    echo "FAILED: the builder used the ArduinoJson library"; return 1
  fi
  if [ -z "$map" ]; then echo "FAILED: no linker map in $out"; return 1; fi
  if grep -q "ArduinoJson" "$map"; then
    echo "FAILED: the linker map names ArduinoJson ($map)"; return 1
  fi
  echo "no ArduinoJson in the map: ok"
}

FAILED=0
for entry in "${BOARDS[@]}"; do
  fqbn="${entry%%|*}"
  sketch="${entry##*|}"
  [ -n "$FILTER" ] && [[ "$fqbn" != *"$FILTER"* ]] && continue
  out="$ROOT/build/compile/${fqbn//[:=]/_}_$(basename "$sketch")"
  mkdir -p "$out"
  echo "== $fqbn  $sketch"
  if "${CLI[@]}" compile --fqbn "$fqbn" --library "$ROOT" --build-path "$out" --warnings default \
      "$ROOT/$sketch" > "$out/compile.log" 2>&1; then
    # ESP8266 prints its own summary: RAM (data + rodata + bss), IRAM, and code in flash (IROM).
    grep -E "^(Sketch uses|Global variables use|. Variables and constants in RAM|. Instruction RAM|. Code in flash)" \
      "$out/compile.log" || tail -3 "$out/compile.log"
    if [[ "$(basename "$sketch")" == Lite* ]]; then check_no_json "$out" || FAILED=1; fi
  else
    FAILED=1
    tail -30 "$out/compile.log"
    echo "FAILED: $fqbn"
  fi
done
exit $FAILED

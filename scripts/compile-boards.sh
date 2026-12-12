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

# FQBN | sketch
BOARDS=(
  "esp32:esp32:esp32|examples/RelayButton"
  "esp32:esp32:esp32|examples/ProvisionedRelay"
  "esp32:esp32:esp32|examples/MqttSleepySensor"
  "esp32:esp32:esp32:PartitionScheme=min_spiffs|examples/OtaRelay"
  "esp32:esp32:esp32|examples/ReliableDispenser"
  "rp2040:rp2040:rpipicow|examples/PicoWRelayButton"
  "rp2040:rp2040:rpipico2w|examples/PicoWRelayButton"
  "rp2040:rp2040:rpipico2w:arch=riscv|examples/PicoWRelayButton"
  "esp8266:esp8266:nodemcuv2|examples/ESP8266RelayButton"
)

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
  else
    FAILED=1
    tail -30 "$out/compile.log"
    echo "FAILED: $fqbn"
  fi
done
exit $FAILED

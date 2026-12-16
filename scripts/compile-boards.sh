#!/usr/bin/env bash
# Compiles the example sketches for every supported board with arduino-cli and prints flash and static RAM use.
#   scripts/compile-boards.sh                      # all boards
#   scripts/compile-boards.sh rpipicow             # boards whose FQBN contains this text (esp8266: the NodeMCU)
#   scripts/compile-boards.sh esp32:esp32:esp32 swap   # only the "change one #include" check, on that board
#   ARDUINO_CLI_CONFIG=path/to/arduino-cli.yaml scripts/compile-boards.sh
# Needs the cores (esp32:esp32 4.0.0, rp2040:rp2040 6.5.0, esp8266:esp8266 3.1.2) and the libraries ArduinoJson 7 and WebSockets 2.7.2
# installed. Builds run one at a time.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CLI=(arduino-cli)
[ -n "${ARDUINO_CLI_CONFIG:-}" ] && CLI+=(--config-file "$ARDUINO_CLI_CONFIG")
FILTER="${1:-}"
ONLY="${2:-}"

# FQBN | sketch | build. "lite" and "full" compile a shared example with that header: the sketch is copied and only its
# #include line changed, so these entries prove that one line moves a sketch between the builds. "own" compiles the
# sketch as it is. ESP32 full builds use the "Minimal SPIFFS" partition (1.9 MB app): the full build with TLS, JSON and
# the journal is ~1.27 MB and leaves under 4% of the default 1.25 MB app partition (and does not fit it on the C3).
# RelayButton also builds once on the default partition, as a canary. Lite builds must link no ArduinoJson: the check
# below fails the build if the map or the library list names it.
# "nolite": a sketch that uses what only the full build has, with the Lite header: it must not compile, and the
# compiler must say to include <AgentRuntimeEdge.h>.
BOARDS=(
  "esp32:esp32:esp32|examples/RelayButton|full"
  "esp32:esp32:esp32|examples/RelayButton|lite"
  "esp32:esp32:esp32:PartitionScheme=min_spiffs|examples/ProfileRelayButton|full"
  "esp32:esp32:esp32|examples/ProfileRelayButton|lite"
  "esp8266:esp8266:nodemcuv2|examples/RelayButton|full"
  "esp8266:esp8266:nodemcuv2|examples/RelayButton|lite"
  "esp8266:esp8266:nodemcuv2|examples/ProfileRelayButton|full"
  "esp8266:esp8266:nodemcuv2|examples/ProfileRelayButton|lite"
  "rp2040:rp2040:rpipicow|examples/RelayButton|full"
  "rp2040:rp2040:rpipicow|examples/RelayButton|lite"
  "rp2040:rp2040:rpipicow|examples/ProfileRelayButton|full"
  "rp2040:rp2040:rpipicow|examples/ProfileRelayButton|lite"
  "esp32:esp32:esp32c3:PartitionScheme=min_spiffs|examples/RelayButton|full"
  "esp32:esp32:esp32c3|examples/ProfileRelayButton|lite"
  "esp32:esp32:esp32|examples/MqttSleepySensor|nolite"
  "esp32:esp32:esp32|examples/OtaRelay|nolite"
  "esp32:esp32:esp32|examples/ProvisionedRelay|nolite"
  "esp32:esp32:esp32|examples/ReliableDispenser|nolite"
  "esp32:esp32:esp32:PartitionScheme=min_spiffs|examples/ProvisionedRelay|own"
  "esp32:esp32:esp32:PartitionScheme=min_spiffs|examples/MqttSleepySensor|own"
  "esp32:esp32:esp32:PartitionScheme=min_spiffs|examples/OtaRelay|own"
  "esp32:esp32:esp32:PartitionScheme=min_spiffs|examples/ReliableDispenser|own"
  "rp2040:rp2040:rpipicow|examples/PicoWRelayButton|own"
  "rp2040:rp2040:rpipico2w|examples/PicoWRelayButton|own"
  "rp2040:rp2040:rpipico2w:arch=riscv|examples/PicoWRelayButton|own"
  "esp8266:esp8266:nodemcuv2|examples/ESP8266RelayButton|own"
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

# swap_include <sketch dir> <full|lite>: prints the folder of a copy whose library #include names that build.
swap_include() {
  local src="$ROOT/$1" name header dst
  name="$(basename "$1")"
  header=AgentRuntimeEdge.h
  [ "$2" = lite ] && header=AgentRuntimeEdgeLite.h
  dst="$ROOT/build/swap/$2/$name"
  rm -rf "$dst" && mkdir -p "$dst"
  cp "$src"/*.ino "$dst/"
  cp "$src"/*.h "$dst/" 2>/dev/null || true
  sed -i.bak -E "s|^#include <AgentRuntimeEdge(Lite)?\.h>|#include <$header>|" "$dst/$name.ino" && rm "$dst/$name.ino.bak"
  if [ "$(diff "$src/$name.ino" "$dst/$name.ino" | grep -c '^>')" -gt 1 ]; then echo "more than one line changed" >&2; return 1; fi
  echo "$dst"
}

FAILED=0
for entry in "${BOARDS[@]}"; do
  IFS='|' read -r fqbn sketch build <<< "$entry"
  [ -n "$FILTER" ] && [[ "$fqbn" != *"$FILTER"* ]] && continue
  [ "$ONLY" = swap ] && [ "$build" = own ] && continue
  out="$ROOT/build/compile/${fqbn//[:=]/_}_$(basename "$sketch")_$build"
  mkdir -p "$out"
  echo "== $fqbn  $sketch  ($build)"
  dir="$ROOT/$sketch"
  [ "$build" != own ] && dir="$(swap_include "$sketch" "${build/nolite/lite}")"
  if "${CLI[@]}" compile --fqbn "$fqbn" --library "$ROOT" --build-path "$out" --warnings default \
      "$dir" > "$out/compile.log" 2>&1; then
    if [ "$build" = nolite ]; then FAILED=1; echo "FAILED: compiles with the Lite header"; continue; fi
    # ESP8266 prints its own summary: RAM (data + rodata + bss), IRAM, and code in flash (IROM).
    grep -E "^(Sketch uses|Global variables use|. Variables and constants in RAM|. Instruction RAM|. Code in flash)" \
      "$out/compile.log" || tail -3 "$out/compile.log"
    if [ "$build" = lite ]; then check_no_json "$out" || FAILED=1; fi
  elif [ "$build" = nolite ] && grep -q "Include <AgentRuntimeEdge.h> instead" "$out/compile.log"; then
    grep -m1 -o "[^\"]*Include <AgentRuntimeEdge.h> instead.*" "$out/compile.log"
  else
    FAILED=1
    tail -30 "$out/compile.log"
    echo "FAILED: $fqbn"
  fi
done
exit $FAILED

#!/usr/bin/env bash
# Runs the conformance server against the host build of the protocol core.
#   scripts/run-conformance.sh            # quick run (about a minute)
#   scripts/run-conformance.sh -soak 1h   # extra flags go to the server
#   PROVISION=1 scripts/run-conformance.sh   # the client provisions itself first (key kept in build/edge.key)
#   OTA=1 scripts/run-conformance.sh         # the over-the-air update checks instead (server -ota, client --ota)
#   MQTT=1 scripts/run-conformance.sh        # the checklist over MQTT (server -mqtt -mqtt-tcp, client --mqtt)
#   RELIABILITY=1 scripts/run-conformance.sh # the reliability checks RC1-RC10 (server -reliability; the server
#                                            # adds --reliability --store DIR and restarts the client after every exit)
#   RELIABILITY=1 MQTT=1 scripts/run-conformance.sh   # the same over MQTT
#   COMPACT=1 scripts/run-conformance.sh     # the codec checks C1-C11 (server -compact), WebSocket only
#   CODEC=json scripts/run-conformance.sh    # one pass in JSON v2 only (default: both codecs, one pass each)
#   CODEC=compact scripts/run-conformance.sh # one pass in the compact codec only
# One client binary, two builds: the server adds --codec json (the full build, host_client.cpp) or --codec compact
# (the Lite build, host_lite.cpp) for each pass. RELIABILITY, MQTT, PROVISION and OTA run JSON only unless CODEC is
# set: Lite has none of them.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
source "$ROOT/scripts/host-env.sh"
PORT="${PORT:-8787}"
STATE="$ROOT/build"  # paths the server and the client open: Windows programs need C:/..., not Git Bash's /c/...
command -v cygpath >/dev/null 2>&1 && STATE="$(cygpath -m "$STATE")"

mkdir -p "$ROOT/build"
"$CXX" $CXXFLAGS -DEDGE_TEST_HOOKS -I "$ROOT/src" -I "$ROOT/test/host" -I "$ARDUINOJSON_DIR" -I "$MBEDTLS_INC" \
  "$ROOT/src/edge/EdgeClient.cpp" "$ROOT/src/edge/EdgeReliability.cpp" "$ROOT/src/edge/EdgeJsonValues.cpp" "$ROOT/src/edge/EdgeOta.cpp" "$ROOT/src/edge/EdgeOtaManifest.cpp" \
  "$ROOT/test/host/HostWsTransport.cpp" "$ROOT/test/host/HostMqttTransport.cpp" "$ROOT/test/host/HostHttpClient.cpp" "$ROOT/test/host/HostOtaPlatform.cpp" \
  "$ROOT/test/host/host_client.cpp" "$ROOT/test/host/host_lite.cpp" "$MBEDTLS_LIB" \
  -o "$ROOT/build/host_client$EXE" $LIBS $MBEDTLS_LIBS
(cd "$ROOT/conformance" && go build -o "$ROOT/build/edge-conformance$EXE" .)

# The server runs every check group once per codec (CODEC=both, the default: JSON v2, then compact) and starts the
# client itself for each pass (-client), adding --codec and the pass's flags (--reliability --store DIR for the
# reliability device, --profile/--compact-checks/--max-rx in the codec checks), and starting it again whenever it exits
# with a code other than 0, like a board booting. CODEC=json runs one JSON pass without --codec (a client without the
# flag works as before); CODEC=compact one compact pass (--codec compact: the Lite build).
DEFAULT_CODEC=both
[ -n "${RELIABILITY:-}${MQTT:-}${PROVISION:-}${OTA:-}" ] && DEFAULT_CODEC=json
CODEC="${CODEC:-$DEFAULT_CODEC}"
SERVER_ARGS=(-quick -addr "127.0.0.1:$PORT" -codec "$CODEC")
[ -n "${OTA:-}" ] && SERVER_ARGS+=(-ota)
[ -n "${RELIABILITY:-}" ] && SERVER_ARGS+=(-reliability)
[ -n "${COMPACT:-}" ] && SERVER_ARGS+=(-compact)
MQTT_PORT=$((PORT + 1))
[ -n "${MQTT:-}" ] && SERVER_ARGS+=(-mqtt -mqtt-tcp "127.0.0.1:$MQTT_PORT")
CLIENT_ARGS=(--port "$PORT")
[ -n "${MQTT:-}" ] && CLIENT_ARGS=(--port "$MQTT_PORT" --mqtt)
if [ -n "${PROVISION:-}" ]; then
  rm -f "$ROOT/build/edge.key"  # a fresh board: no stored key
  CLIENT_ARGS+=(--provision arp_pk_conformance_localtest --key "" --key-file "$STATE/edge.key")
fi
if [ -n "${OTA:-}" ]; then
  rm -rf "$ROOT/build/ota-state" && mkdir -p "$ROOT/build/ota-state"  # a fresh board: slot app0, empty NVS
  CLIENT_ARGS+=(--ota "$STATE/ota-state" --seconds 300)
fi
# The reliability client exits 137 at a crash fault, 3 on "restart", 4 after a factory reset: the server starts it
# again (each pass gets a fresh store directory from the server).
[ -n "${RELIABILITY:-}" ] && CLIENT_ARGS+=(--seconds 3000)
: > "$ROOT/build/host_client.log"
set +e
"$ROOT/build/edge-conformance$EXE" "${SERVER_ARGS[@]}" -client "$STATE/host_client$EXE ${CLIENT_ARGS[*]}" \
  -client-log "$ROOT/build/host_client.log" "$@" > "$ROOT/build/conformance.log" 2>&1
CODE=$?
pkill -f "host_client$EXE" 2>/dev/null || taskkill //F //IM "host_client$EXE" >/dev/null 2>&1 || true
set -e
cat "$ROOT/build/conformance.log"
echo "(client log: build/host_client.log)"
exit $CODE

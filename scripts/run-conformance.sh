#!/usr/bin/env bash
# Runs the conformance server against the host build of the protocol core.
#   scripts/run-conformance.sh            # quick run (about a minute)
#   scripts/run-conformance.sh -soak 1h   # extra flags go to the server
#   PROVISION=1 scripts/run-conformance.sh   # the client provisions itself first (key kept in build/edge.key)
#   OTA=1 scripts/run-conformance.sh         # the over-the-air update checks instead (server -ota, client --ota)
#   MQTT=1 scripts/run-conformance.sh        # the checklist over MQTT (server -mqtt -mqtt-tcp, client --mqtt)
#   RELIABILITY=1 scripts/run-conformance.sh # the reliability checks RC1-RC10 (server -reliability, client
#                                            # --reliability --store build/rel-store, restarted after every exit)
#   RELIABILITY=1 MQTT=1 scripts/run-conformance.sh   # the same over MQTT
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
source "$ROOT/scripts/host-env.sh"
PORT="${PORT:-8787}"

mkdir -p "$ROOT/build"
"$CXX" $CXXFLAGS -DEDGE_TEST_HOOKS -I "$ROOT/src" -I "$ROOT/test/host" -I "$ARDUINOJSON_DIR" -I "$MBEDTLS_INC" \
  "$ROOT/src/edge/EdgeClient.cpp" "$ROOT/src/edge/EdgeReliability.cpp" "$ROOT/src/edge/EdgeOta.cpp" "$ROOT/src/edge/EdgeOtaManifest.cpp" \
  "$ROOT/test/host/HostWsTransport.cpp" "$ROOT/test/host/HostMqttTransport.cpp" "$ROOT/test/host/HostHttpClient.cpp" "$ROOT/test/host/HostOtaPlatform.cpp" \
  "$ROOT/test/host/host_client.cpp" "$MBEDTLS_LIB" \
  -o "$ROOT/build/host_client$EXE" $LIBS $MBEDTLS_LIBS
(cd "$ROOT/conformance" && go build -o "$ROOT/build/edge-conformance$EXE" .)

SERVER_ARGS=(-quick -addr "127.0.0.1:$PORT")
[ -n "${OTA:-}" ] && SERVER_ARGS+=(-ota)
[ -n "${RELIABILITY:-}" ] && SERVER_ARGS+=(-reliability)
MQTT_PORT=$((PORT + 1))
[ -n "${MQTT:-}" ] && SERVER_ARGS+=(-mqtt -mqtt-tcp "127.0.0.1:$MQTT_PORT")
"$ROOT/build/edge-conformance$EXE" "${SERVER_ARGS[@]}" "$@" > "$ROOT/build/conformance.log" 2>&1 &
SERVER=$!
sleep 1
CLIENT_ARGS=(--port "$PORT")
[ -n "${MQTT:-}" ] && CLIENT_ARGS=(--port "$MQTT_PORT" --mqtt)
if [ -n "${PROVISION:-}" ]; then
  rm -f "$ROOT/build/edge.key"  # a fresh board: no stored key
  CLIENT_ARGS+=(--provision arp_pk_conformance_localtest --key "" --key-file "$ROOT/build/edge.key")
fi
if [ -n "${OTA:-}" ]; then
  rm -rf "$ROOT/build/ota-state" && mkdir -p "$ROOT/build/ota-state"  # a fresh board: slot app0, empty NVS
  CLIENT_ARGS+=(--ota "$ROOT/build/ota-state" --seconds 300)
fi
if [ -n "${RELIABILITY:-}" ]; then
  # A fresh board: empty store and test state. The client exits 137 at a crash fault, 3 on "restart", 4 after a
  # factory reset; the loop starts it again like a board booting, until it exits 0 (close revoked or time limit).
  rm -rf "$ROOT/build/rel-store" "$ROOT/build/rel-store.state"
  CLIENT_ARGS+=(--reliability --store "$ROOT/build/rel-store" --seconds 3000)
  ( set +e; : > "$ROOT/build/host_client.log"
    while true; do
      "$ROOT/build/host_client$EXE" "${CLIENT_ARGS[@]}" >> "$ROOT/build/host_client.log" 2>&1
      code=$?
      echo "[runner] client exited $code" >> "$ROOT/build/host_client.log"
      [ $code -eq 0 ] && break
    done ) &
  CLIENT=$!
else
  "$ROOT/build/host_client$EXE" "${CLIENT_ARGS[@]}" > "$ROOT/build/host_client.log" 2>&1 &
  CLIENT=$!
fi
set +e
wait $SERVER
CODE=$?
kill $CLIENT 2>/dev/null
pkill -f "host_client$EXE" 2>/dev/null || taskkill //F //IM "host_client$EXE" >/dev/null 2>&1 || true
wait $CLIENT 2>/dev/null
set -e
cat "$ROOT/build/conformance.log"
echo "(client log: build/host_client.log)"
exit $CODE

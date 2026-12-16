#!/usr/bin/env bash
# Builds the protocol core on the desktop and runs the host tests.
#   CXX=g++ scripts/run-host-tests.sh          (default compiler: c++, else clang++, else g++)
#   ARDUINOJSON_DIR=/path/to/ArduinoJson/src scripts/run-host-tests.sh
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
source "$ROOT/scripts/host-env.sh"

mkdir -p "$ROOT/build"
"$CXX" $CXXFLAGS -I "$ROOT/src" -I "$ROOT/test/host" -I "$ARDUINOJSON_DIR" \
  "$ROOT/src/edge/EdgeClient.cpp" "$ROOT/src/edge/EdgeReliability.cpp" "$ROOT/src/edge/EdgeJsonValues.cpp" "$ROOT/test/host/test_core.cpp" -o "$ROOT/build/test_core$EXE"
"$ROOT/build/test_core$EXE"; echo

# The same suite with the 16 KB frame cap the RP2040 (Pico W, Pico 2 W) build uses.
echo "-- with EDGE_MAX_FRAME_BYTES=16384 (RP2040 default)"
"$CXX" $CXXFLAGS -DEDGE_MAX_FRAME_BYTES=16384 -I "$ROOT/src" -I "$ROOT/test/host" -I "$ARDUINOJSON_DIR" \
  "$ROOT/src/edge/EdgeClient.cpp" "$ROOT/src/edge/EdgeReliability.cpp" "$ROOT/src/edge/EdgeJsonValues.cpp" "$ROOT/test/host/test_core.cpp" -o "$ROOT/build/test_core_16k$EXE"
"$ROOT/build/test_core_16k$EXE"; echo

# And with the 8 KB cap of the ESP8266 build.
echo "-- with EDGE_MAX_FRAME_BYTES=8192 (ESP8266 default)"
"$CXX" $CXXFLAGS -DEDGE_MAX_FRAME_BYTES=8192 -I "$ROOT/src" -I "$ROOT/test/host" -I "$ARDUINOJSON_DIR" \
  "$ROOT/src/edge/EdgeClient.cpp" "$ROOT/src/edge/EdgeReliability.cpp" "$ROOT/src/edge/EdgeJsonValues.cpp" "$ROOT/test/host/test_core.cpp" -o "$ROOT/build/test_core_8k$EXE"
"$ROOT/build/test_core_8k$EXE"; echo

# Reliability (protocol v2): journal, outbox, budget, epoch, generation, health, with a fake clock and store.
echo "-- reliability"
"$CXX" $CXXFLAGS -I "$ROOT/src" -I "$ROOT/test/host" -I "$ARDUINOJSON_DIR" \
  "$ROOT/src/edge/EdgeClient.cpp" "$ROOT/src/edge/EdgeReliability.cpp" "$ROOT/src/edge/EdgeJsonValues.cpp" "$ROOT/test/host/test_reliability.cpp" \
  -o "$ROOT/build/test_reliability$EXE"
"$ROOT/build/test_reliability$EXE"; echo

"$CXX" $CXXFLAGS -I "$ROOT/src" -I "$ROOT/test/host" -I "$ARDUINOJSON_DIR" \
  "$ROOT/src/edge/EdgeClient.cpp" "$ROOT/src/edge/EdgeReliability.cpp" "$ROOT/src/edge/EdgeJsonValues.cpp" "$ROOT/test/host/HostWsTransport.cpp" "$ROOT/test/host/test_transport.cpp" \
  -o "$ROOT/build/test_transport$EXE" $LIBS
"$ROOT/build/test_transport$EXE"; echo

# Over-the-air updates: the shared manifest vectors and the update flow against a fake platform (mbedTLS from
# host-env.sh, the same API as the ESP32 core).
echo "-- over-the-air updates"
"$CXX" $CXXFLAGS -I "$ROOT/src" -I "$ROOT/test/host" -I "$ARDUINOJSON_DIR" -I "$MBEDTLS_INC" \
  "$ROOT/src/edge/EdgeClient.cpp" "$ROOT/src/edge/EdgeReliability.cpp" "$ROOT/src/edge/EdgeJsonValues.cpp" "$ROOT/src/edge/EdgeOta.cpp" "$ROOT/src/edge/EdgeOtaManifest.cpp" \
  "$ROOT/test/host/test_ota.cpp" "$MBEDTLS_LIB" -o "$ROOT/build/test_ota$EXE" $LIBS $MBEDTLS_LIBS
"$ROOT/build/test_ota$EXE" "$ROOT/test/vectors/ota_vectors.json"
echo

# The sketch API (test_api.cpp), the same test source on both builds: with the full build's header, then with Lite's.
for build in full lite; do
  echo "-- sketch API, $build build"
  DEFS=""
  [ "$build" = lite ] && DEFS="-DAPI_LITE"
  "$CXX" $CXXFLAGS $DEFS -I "$ROOT/src" -I "$ROOT/test/host" -I "$ARDUINOJSON_DIR" \
    "$ROOT/src/edge/EdgeClient.cpp" "$ROOT/src/edge/EdgeReliability.cpp" "$ROOT/src/edge/EdgeJsonValues.cpp" \
    "$ROOT/test/host/wire_json.cpp" "$ROOT/test/host/test_api.cpp" -o "$ROOT/build/test_api_$build$EXE"
  "$ROOT/build/test_api_$build$EXE"; echo
done

# Full and Lite by changing the #include only, with a generated profile header that has enum, object and array fields.
for build in full lite; do
  echo "-- profile with nested fields, $build build"
  DEFS=""
  [ "$build" = lite ] && DEFS="-DAPI_LITE"
  "$CXX" $CXXFLAGS $DEFS -I "$ROOT/src" -I "$ROOT/test/host" -I "$ARDUINOJSON_DIR" \
    "$ROOT/src/edge/EdgeClient.cpp" "$ROOT/src/edge/EdgeReliability.cpp" "$ROOT/src/edge/EdgeJsonValues.cpp" \
    "$ROOT/test/host/wire_json.cpp" "$ROOT/test/host/swap_platform.cpp" "$ROOT/test/host/test_profile_swap.cpp" \
    -o "$ROOT/build/test_profile_swap_$build$EXE"
  "$ROOT/build/test_profile_swap_$build$EXE"; echo
done

# The Lite build (compact codec, profiles, typed values) without ArduinoJson on the include path: it must compile
# and pass with no JSON library at all. The vectors are the relay's (agentruntime-mcp-go relay/edgecodec testdata).
echo "-- lite (compact protocol, no ArduinoJson)"
"$CXX" $CXXFLAGS -I "$ROOT/src" -I "$ROOT/test/host" "$ROOT/test/host/test_lite.cpp" -o "$ROOT/build/test_lite$EXE"
"$ROOT/build/test_lite$EXE"
echo

# What Lite does not have must not compile with its header, and the error must say which header to include.
echo "-- full-only features under the Lite header"
bash "$ROOT/scripts/check-needs-full.sh"

#!/usr/bin/env bash
# Builds the protocol core on the desktop and runs the host tests.
#   CXX=g++ scripts/run-host-tests.sh          (default compiler: c++, else clang++, else g++)
#   ARDUINOJSON_DIR=/path/to/ArduinoJson/src scripts/run-host-tests.sh
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
source "$ROOT/scripts/host-env.sh"

mkdir -p "$ROOT/build"
"$CXX" $CXXFLAGS -I "$ROOT/src" -I "$ROOT/test/host" -I "$ARDUINOJSON_DIR" \
  "$ROOT/src/edge/EdgeClient.cpp" "$ROOT/test/host/test_core.cpp" -o "$ROOT/build/test_core$EXE"
"$ROOT/build/test_core$EXE" && echo

# The same suite with the 16 KB frame cap the RP2040 (Pico W, Pico 2 W) build uses.
echo "-- with EDGE_MAX_FRAME_BYTES=16384 (RP2040 default)"
"$CXX" $CXXFLAGS -DEDGE_MAX_FRAME_BYTES=16384 -I "$ROOT/src" -I "$ROOT/test/host" -I "$ARDUINOJSON_DIR" \
  "$ROOT/src/edge/EdgeClient.cpp" "$ROOT/test/host/test_core.cpp" -o "$ROOT/build/test_core_16k$EXE"
"$ROOT/build/test_core_16k$EXE" && echo

"$CXX" $CXXFLAGS -I "$ROOT/src" -I "$ROOT/test/host" -I "$ARDUINOJSON_DIR" \
  "$ROOT/src/edge/EdgeClient.cpp" "$ROOT/test/host/HostWsTransport.cpp" "$ROOT/test/host/test_transport.cpp" \
  -o "$ROOT/build/test_transport$EXE" $LIBS
"$ROOT/build/test_transport$EXE"

# Shared settings for the host builds (sourced by the run-*.sh scripts).
# Finds a C++17 compiler and ArduinoJson 7 (fetches it into build/third_party when it is not installed).
ARDUINOJSON_VERSION="v7.4.3"

if [ -z "${CXX:-}" ]; then
  for c in c++ clang++ g++; do
    if command -v "$c" >/dev/null 2>&1; then CXX="$c"; break; fi
  done
fi
[ -n "${CXX:-}" ] || { echo "no C++ compiler found (set CXX)"; exit 2; }

CXXFLAGS="${CXXFLAGS:--std=c++17 -O1 -Wall -Wextra}"
EXE=""
LIBS=""
case "$(uname -s 2>/dev/null)" in
  MINGW*|MSYS*|CYGWIN*)
    EXE=".exe"
    LIBS="-lws2_32"
    # clang targeting MSVC: allow an older clang with a newer MSVC STL.
    if "$CXX" --version 2>/dev/null | grep -q "windows-msvc"; then
      CXXFLAGS="$CXXFLAGS -D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH -D_CRT_SECURE_NO_WARNINGS"
    fi
    ;;
esac

if [ -z "${ARDUINOJSON_DIR:-}" ]; then
  for d in "$HOME/Arduino/libraries/ArduinoJson/src" "$HOME/Documents/Arduino/libraries/ArduinoJson/src" \
           "$ROOT/build/third_party/ArduinoJson/src"; do
    if [ -f "$d/ArduinoJson.h" ]; then ARDUINOJSON_DIR="$d"; break; fi
  done
fi
if [ -z "${ARDUINOJSON_DIR:-}" ]; then
  echo "fetching ArduinoJson $ARDUINOJSON_VERSION into build/third_party"
  mkdir -p "$ROOT/build/third_party"
  git clone --quiet --depth 1 --branch "$ARDUINOJSON_VERSION" https://github.com/bblanchon/ArduinoJson.git \
    "$ROOT/build/third_party/ArduinoJson"
  ARDUINOJSON_DIR="$ROOT/build/third_party/ArduinoJson/src"
fi

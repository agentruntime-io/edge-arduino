# Shared settings for the host builds (sourced by the run-*.sh scripts).
# Finds a C++17 compiler and ArduinoJson 7 (fetches it into build/third_party when it is not installed).
: "${ROOT:?set ROOT to the repository folder before sourcing host-env.sh}"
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

# mbedTLS for the over-the-air update checks (EdgeOtaManifest.cpp uses the same mbedTLS APIs the ESP32 core ships:
# pk parse/write/verify and md). Fetched like ArduinoJson (a shallow clone of the 3.6 LTS tag, trimmed to the library
# sources) and built once into build/third_party/libmbedcrypto.a.
MBEDTLS_VERSION="v3.6.8"
if [ -z "${CC:-}" ]; then
  case "$CXX" in
    *clang++*) CC="${CXX%++}" ;;
    *g++*) CC="${CXX%++}cc" ;;
  esac
  if [ -z "${CC:-}" ] || ! command -v "$CC" >/dev/null 2>&1; then
    for c in cc clang gcc; do
      if command -v "$c" >/dev/null 2>&1; then CC="$c"; break; fi
    done
  fi
fi
if [ -z "${AR:-}" ]; then
  for a in llvm-ar ar; do
    if command -v "$a" >/dev/null 2>&1; then AR="$a"; break; fi
  done
fi
MBEDTLS_DIR="${MBEDTLS_DIR:-$ROOT/build/third_party/mbedtls}"
if [ ! -f "$MBEDTLS_DIR/include/mbedtls/pk.h" ]; then
  echo "fetching mbedTLS $MBEDTLS_VERSION into build/third_party"
  mkdir -p "$ROOT/build/third_party"
  git clone --quiet --depth 1 --branch "$MBEDTLS_VERSION" https://github.com/Mbed-TLS/mbedtls.git "$MBEDTLS_DIR"
  (cd "$MBEDTLS_DIR" && rm -rf .git tests framework docs programs ChangeLog.d visualc doxygen scripts configs)
fi
MBEDTLS_LIB="$ROOT/build/third_party/libmbedcrypto.a"
if [ ! -f "$MBEDTLS_LIB" ]; then
  echo "building mbedTLS crypto (once) with $CC"
  OBJDIR="$ROOT/build/third_party/mbedtls-obj"
  mkdir -p "$OBJDIR"
  CRYPTO_SRCS=$(sed -n '/^OBJS_CRYPTO=/,/^$/p' "$MBEDTLS_DIR/library/Makefile" | tr -d '\\' | tr ' \t' '\n\n' |
                grep '\.o$' | sed 's/\.o$//')
  MBEDTLS_CFLAGS="-O1 -D_CRT_SECURE_NO_WARNINGS -I $MBEDTLS_DIR/include -I $MBEDTLS_DIR/library"
  for f in $CRYPTO_SRCS; do
    "$CC" $MBEDTLS_CFLAGS -c "$MBEDTLS_DIR/library/$f.c" -o "$OBJDIR/$f.o" || exit 2
  done
  "$AR" rcs "$MBEDTLS_LIB" "$OBJDIR"/*.o || exit 2
  rm -rf "$OBJDIR"
fi
MBEDTLS_INC="$MBEDTLS_DIR/include"
MBEDTLS_LIBS=""
case "$(uname -s 2>/dev/null)" in
  MINGW*|MSYS*|CYGWIN*) MBEDTLS_LIBS="-lbcrypt" ;;  # entropy_poll.c on Windows
esac

// AgentRuntime Edge device library - ESP8266 transport adapter.
// SPDX-License-Identifier: MIT
#if defined(ARDUINO_ARCH_ESP8266)

#include "EdgeEsp8266Transport.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "EdgeRootCA.h"

namespace {

// Days since 1970-01-01 for a civil date (proleptic Gregorian), H. Hinnant's days_from_civil.
long daysFromCivil(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  const long era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<long>(doe) - 719468;
}

}  // namespace

EdgeEsp8266Transport::EdgeEsp8266Transport() : _ca(EDGE_ROOT_CA_PEM) {
  _ws.onEvent([this](WStype_t type, uint8_t* payload, size_t length) { handleEvent(type, payload, length); });
}

EdgeEsp8266Transport::~EdgeEsp8266Transport() {
  close();
  delete _anchors;
}

void EdgeEsp8266Transport::setCACert(const char* pem) { _ca = pem; }

const char* EdgeEsp8266Transport::clockSourceName(ClockSource s) {
  switch (s) {
    case ClockSource::AlreadySet:
      return "already_set";
    case ClockSource::Ntp:
      return "ntp";
    case ClockSource::BuildTime:
      return "build_time";
    default:
      return "none";
  }
}

uint32_t EdgeEsp8266Transport::buildTime() {
  // __DATE__ is "Mmm dd yyyy" (day padded with a space), __TIME__ is "hh:mm:ss".
  static const char kMonths[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
  const char* date = __DATE__;
  const char* tm = __TIME__;
  char mon[4] = {date[0], date[1], date[2], 0};
  const char* at = strstr(kMonths, mon);
  unsigned month = at ? static_cast<unsigned>((at - kMonths) / 3 + 1) : 1;
  unsigned day = static_cast<unsigned>(atoi(date + 4));
  int year = atoi(date + 7);
  long days = daysFromCivil(year, month, day);
  uint32_t secs = static_cast<uint32_t>(atoi(tm)) * 3600u + static_cast<uint32_t>(atoi(tm + 3)) * 60u +
                  static_cast<uint32_t>(atoi(tm + 6));
  return static_cast<uint32_t>(days) * 86400u + secs;
}

bool EdgeEsp8266Transport::connect(const char* host, uint16_t port, const char* path,
                                   const char* authorizationHeader) {
  close();
  _host = host ? host : "";
  _port = port;
  _path = path ? path : "/";
  _auth = authorizationHeader ? authorizationHeader : "";
  _fragments.clear();
  _open = false;
  if (!_tls) {
    startSocket();
    return true;
  }
  // BearSSL rejects certificates outside their validity dates, so the clock must be set first. A clock that is at or
  // after the build day was set by NTP (SNTP keeps it synced once started) or by an earlier fallback.
  if (clockSet()) {
    if (_clockSource == ClockSource::None) _clockSource = ClockSource::AlreadySet;
    // Still on the build-time fallback: ask NTP again in the background (SNTP corrects the clock when it answers).
    if (_clockSource == ClockSource::BuildTime) startNtp();
    startSocket();
    return true;
  }
  if (!_ntpStarted) startNtp();
  log("edge: clock not set; waiting up to %lu ms for NTP", static_cast<unsigned long>(_ntpTimeoutMs));
  _clockWaitFrom = ::millis();
  _stage = Stage::WaitClock;
  return true;
}

bool EdgeEsp8266Transport::clockSet() const {
  // A clock at or after the day before the build was set by NTP or by the fallback; an unset clock starts at 1970.
  return static_cast<uint32_t>(time(nullptr)) + 86400u >= buildTime();
}

void EdgeEsp8266Transport::startNtp() {
  // UTC; SNTP keeps the clock synced once started. configTime restarts SNTP if it was running and does not block
  // (the names are resolved by SNTP itself).
  configTime(0, 0, _ntp1, _ntp2);
  _ntpStarted = true;
}

void EdgeEsp8266Transport::startSocket() {
  // The core owns reconnects: poll() only drives the client between connect() and the disconnect, and the library's
  // own retry interval is irrelevant.
  _ws.setReconnectInterval(0);
  if (_tls) {
    if (!_anchors || _anchorsFrom != _ca) {
      delete _anchors;
      if (_ca == EDGE_ROOT_CA_PEM) {
        // The bundled roots are in flash (PROGMEM), which BearSSL cannot read byte by byte: parse a heap copy.
        size_t n = strlen_P(EDGE_ROOT_CA_PEM);
        char* pem = static_cast<char*>(malloc(n + 1));
        if (pem) memcpy_P(pem, EDGE_ROOT_CA_PEM, n + 1);
        _anchors = new BearSSL::X509List(pem ? pem : "");  // empty list: every handshake fails, never insecure
        free(pem);
      } else {
        _anchors = new BearSSL::X509List(_ca);
      }
      _anchorsFrom = _ca;
    }
    // Always a non-null list, so arduinoWebSockets calls setTrustAnchors() and never its setInsecure() fallback. The
    // X509List overload keeps our list; the const char* overload would parse a new one on every connect (and leak it).
    _ws.beginSslWithCA(_host.c_str(), _port, _path.c_str(), _anchors, "");  // "" = no Sec-WebSocket-Protocol
  } else {
    _ws.begin(_host.c_str(), _port, _path.c_str(), "");
  }
  _ws.setAuthorization(_auth.c_str());  // sends "Authorization: <value>" as given
  // arduinoWebSockets sends "Origin: file://" unless told otherwise, and servers that apply the browser origin
  // check (gorilla/websocket's default) refuse the upgrade with 403. A device is not a browser: send no Origin.
  _ws.setExtraHeaders("");
  _stage = Stage::Running;
}

bool EdgeEsp8266Transport::sendText(const char* data, size_t len) {
  if (!_open) return false;
  return _ws.sendTXT(reinterpret_cast<const uint8_t*>(data), len);
}

bool EdgeEsp8266Transport::sendBinary(const uint8_t* data, size_t len) {
  if (!_open) return false;
  return _ws.sendBIN(const_cast<uint8_t*>(data), len);
}

void EdgeEsp8266Transport::poll() {
  if (_stage == Stage::WaitClock) {
    if (clockSet()) {
      _clockSource = ClockSource::Ntp;
      log("edge: clock set by NTP");
      startSocket();
    } else if (::millis() - _clockWaitFrom >= _ntpTimeoutMs) {
      struct timeval tv = {static_cast<time_t>(buildTime()), 0};
      settimeofday(&tv, nullptr);
      _clockSource = ClockSource::BuildTime;
      log("edge: no NTP answer; clock set to the firmware build time (certificate dates checked against it)");
      startSocket();
    } else {
      return;
    }
  }
  if (_stage != Stage::Running) return;
  _ws.loop();  // connects (blocking TCP + TLS handshake), reads frames, fires handleEvent
  // A failed TCP/TLS connect fires no event; begin() zeroes the failure time, so any value now means it failed.
  if (_stage == Stage::Running && !_open && _ws.lastConnectionFail() != 0) {
    _stage = Stage::Idle;
    if (_onDisconnect) _onDisconnect(_discCtx, 0);
  }
}

void EdgeEsp8266Transport::close() {
  if (_stage == Stage::WaitClock) _stage = Stage::Idle;
  if (_stage == Stage::Idle && !_open) return;
  _closing = true;
  _ws.disconnect();
  _closing = false;
  _stage = Stage::Idle;
  _open = false;
  _fragments.clear();
}

void EdgeEsp8266Transport::handleEvent(WStype_t type, uint8_t* payload, size_t length) {
  switch (type) {
    case WStype_CONNECTED:
      _open = true;
      break;
    case WStype_TEXT:
      if (_onText) _onText(_textCtx, reinterpret_cast<const char*>(payload), length);
      break;
    case WStype_BIN:
      if (_onBinary) _onBinary(_binaryCtx, payload, length);
      break;
    case WStype_FRAGMENT_TEXT_START:
      _fragments.assign(reinterpret_cast<const char*>(payload), length);
      break;
    case WStype_FRAGMENT:
      _fragments.append(reinterpret_cast<const char*>(payload), length);
      break;
    case WStype_FRAGMENT_FIN:
      _fragments.append(reinterpret_cast<const char*>(payload), length);
      if (_onText) _onText(_textCtx, _fragments.data(), _fragments.size());
      _fragments.clear();
      break;
    case WStype_DISCONNECTED: {
      // A drop found by WebSocketsClient::loop() fires this event inside that loop(), which then reconnects at once
      // because the reconnect interval is 0, bypassing the core's backoff. Block that; connect() sets it back to 0.
      _ws.setReconnectInterval(0xFFFFFFFFUL);
      bool wasActive = _stage == Stage::Running;
      _stage = Stage::Idle;
      _open = false;
      if (_closing || !wasActive) break;
      // A refused handshake arrives as "HTTP 401" or "WebSocket handshake failed - HTTP 401".
      int status = 0;
      if (payload && length) {
        std::string reason(reinterpret_cast<const char*>(payload), length);
        size_t at = reason.rfind("HTTP ");
        if (at != std::string::npos) status = atoi(reason.c_str() + at + 5);
      }
      if (_onDisconnect) _onDisconnect(_discCtx, status);
      break;
    }
    default:
      break;  // binary frames are not part of the protocol; WebSocket ping/pong is handled by the library
  }
}

void EdgeEsp8266Transport::log(const char* fmt, ...) {
  if (!_log) return;
  char buf[160];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  _log(buf);
}

#endif  // ARDUINO_ARCH_ESP8266

// AgentRuntime Edge device library - ESP32 transport adapter.
// SPDX-License-Identifier: MIT
#if defined(ARDUINO_ARCH_ESP32)

#include "EdgeEsp32Transport.h"

#include <stdlib.h>
#include <string.h>

#include "EdgeRootCA.h"

EdgeEsp32Transport::EdgeEsp32Transport() : _ca(EDGE_ROOT_CA_PEM) {
  _ws.onEvent([this](WStype_t type, uint8_t* payload, size_t length) { handleEvent(type, payload, length); });
}

bool EdgeEsp32Transport::connect(const char* host, uint16_t port, const char* path, const char* authorizationHeader) {
  close();
  // The core owns reconnects: poll() only drives the client between connect() and the disconnect, and the library's
  // own retry interval is irrelevant.
  _ws.setReconnectInterval(0);
  if (_tls) {
    _ws.beginSslWithCA(host, port, path, _ca, "");  // "" = no Sec-WebSocket-Protocol header
  } else {
    _ws.begin(host, port, path, "");
  }
  _ws.setAuthorization(authorizationHeader);  // sends "Authorization: <authorizationHeader>" as given
  // arduinoWebSockets sends "Origin: file://" unless told otherwise, and servers that apply the browser origin
  // check (gorilla/websocket's default) refuse the upgrade with 403. A device is not a browser: send no Origin.
  _ws.setExtraHeaders("");
  _fragments.clear();
  _active = true;
  _open = false;
  return true;
}

bool EdgeEsp32Transport::sendText(const char* data, size_t len) {
  if (!_open) return false;
  return _ws.sendTXT(reinterpret_cast<const uint8_t*>(data), len);
}

bool EdgeEsp32Transport::sendBinary(const uint8_t* data, size_t len) {
  if (!_open) return false;
  return _ws.sendBIN(const_cast<uint8_t*>(data), len);
}

void EdgeEsp32Transport::poll() {
  if (!_active) return;
  _ws.loop();  // connects (blocking TCP + TLS handshake), reads frames, fires handleEvent
  // A failed TCP/TLS connect fires no event; begin() zeroes the failure time, so any value now means it failed.
  if (_active && !_open && _ws.lastConnectionFail() != 0) {
    _active = false;
    if (_onDisconnect) _onDisconnect(_discCtx, 0);
  }
}

void EdgeEsp32Transport::close() {
  if (!_active && !_open) return;
  _closing = true;
  _ws.disconnect();
  _closing = false;
  _active = false;
  _open = false;
  _fragments.clear();
}

void EdgeEsp32Transport::handleEvent(WStype_t type, uint8_t* payload, size_t length) {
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
      bool wasActive = _active;
      _active = false;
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

#endif  // ARDUINO_ARCH_ESP32

// AgentRuntime Edge device library - ESP32 MQTT transport adapter (Edge Phase 4).
// SPDX-License-Identifier: MIT
#include "EdgeConfig.h"
// Full (JSON) build only: compiled when ArduinoJson is on the include path (EdgeConfig.h).
#if EDGE_WITH_JSON
#if defined(ARDUINO_ARCH_ESP32)

#include "EdgeEsp32MqttTransport.h"

#include <string.h>

#include "EdgeClient.h"
#include "EdgeRootCA.h"

EdgeEsp32MqttTransport::EdgeEsp32MqttTransport() : _ca(EDGE_ROOT_CA_PEM) {}

EdgeEsp32MqttTransport::~EdgeEsp32MqttTransport() { destroyClient(); }

bool EdgeEsp32MqttTransport::connect(const char* host, uint16_t port, const char* path, const char* authorizationHeader) {
  close();
  std::string auth = authorizationHeader ? authorizationHeader : "";
  static const char kBearer[] = "Bearer ";
  if (auth.compare(0, sizeof(kBearer) - 1, kBearer) == 0) auth.erase(0, sizeof(kBearer) - 1);
  _clientId = EdgeProtocol::endpointIdFromKey(auth);
  if (_clientId.empty()) return false;  // not an endpoint key: nothing to connect with
  _password = auth;
  _up = "edge/v1/" + _clientId + "/up";
  _down = "edge/v1/" + _clientId + "/down";
  if (_tcp) {
    _uri = std::string(_tls ? "mqtts://" : "mqtt://") + host + ":" + std::to_string(port);
  } else {
    _uri = std::string(_tls ? "wss://" : "ws://") + host + ":" + std::to_string(port) + (path ? path : "/v1/edge/mqtt");
  }

  esp_mqtt_client_config_t cfg;
  memset(&cfg, 0, sizeof(cfg));
  cfg.broker.address.uri = _uri.c_str();
  if (_tls) cfg.broker.verification.certificate = _ca;
  cfg.credentials.client_id = _clientId.c_str();
  cfg.credentials.username = _clientId.c_str();
  cfg.credentials.authentication.password = _password.c_str();
  cfg.session.keepalive = _keepalive;
  cfg.session.disable_clean_session = false;  // clean sessions only
  cfg.network.disable_auto_reconnect = true;  // the core owns reconnects (backoff with jitter)
  cfg.network.timeout_ms = 10000;
  cfg.buffer.size = kReceiveBufferBytes;      // one down frame fits (the server keeps them under 15 KB)
  cfg.buffer.out_size = 4096;                 // larger publishes (hello) are written in parts by esp-mqtt
  cfg.task.stack_size = 8192;                 // TLS handshake

  {
    std::lock_guard<std::mutex> g(_mu);
    _inbox.clear();
    _partial.clear();
    _disconnected = false;
    _refusedStatus = 0;
  }
  _client = esp_mqtt_client_init(&cfg);
  if (!_client) return false;
  esp_mqtt_client_register_event(_client, MQTT_EVENT_ANY, &EdgeEsp32MqttTransport::eventThunk, this);
  _active = true;
  _open = false;
  if (esp_mqtt_client_start(_client) != ESP_OK) {
    _active = false;
    destroyClient();
    return false;
  }
  return true;
}

bool EdgeEsp32MqttTransport::sendText(const char* data, size_t len) {
  if (!_open || !_client) return false;
  // QoS 1, not retained (the server refuses retained publishes). Blocks until written to the socket.
  return esp_mqtt_client_publish(_client, _up.c_str(), data, (int)len, 1, 0) >= 0;
}

void EdgeEsp32MqttTransport::poll() {
  std::deque<std::string> frames;
  bool disconnected = false;
  int status = 0;
  {
    std::lock_guard<std::mutex> g(_mu);
    frames.swap(_inbox);
    if (_disconnected) {
      disconnected = true;
      status = _refusedStatus;
      _disconnected = false;
      _refusedStatus = 0;
    }
  }
  for (const std::string& f : frames)
    if (_onText) _onText(_textCtx, f.data(), f.size());
  if (disconnected) {
    destroyClient();
    if (_onDisconnect) _onDisconnect(_discCtx, status);
  }
}

void EdgeEsp32MqttTransport::close() {
  if (!_client) return;
  _closing = true;
  if (_open) {
    // Say goodbye (MQTT DISCONNECT) so frames already published, such as the sleep frame, are taken first. Wait
    // briefly for the client to report the disconnect.
    esp_mqtt_client_disconnect(_client);
    uint32_t start = ::millis();
    while (_open && ::millis() - start < 500) delay(10);
  }
  destroyClient();
  _closing = false;
  std::lock_guard<std::mutex> g(_mu);
  _inbox.clear();
  _partial.clear();
  _disconnected = false;
  _refusedStatus = 0;
}

void EdgeEsp32MqttTransport::destroyClient() {
  _active = false;
  _open = false;
  if (!_client) return;
  esp_mqtt_client_handle_t c = _client;
  _client = nullptr;
  esp_mqtt_client_stop(c);
  esp_mqtt_client_destroy(c);
}

void EdgeEsp32MqttTransport::eventThunk(void* arg, esp_event_base_t, int32_t, void* data) {
  static_cast<EdgeEsp32MqttTransport*>(arg)->onEvent(static_cast<esp_mqtt_event_handle_t>(data));
}

// Runs on the esp-mqtt task: only queue things for poll().
void EdgeEsp32MqttTransport::onEvent(esp_mqtt_event_handle_t e) {
  switch (e->event_id) {
    case MQTT_EVENT_CONNECTED:
      // Ready for hello once the down topic is subscribed, so the welcome cannot be missed.
      esp_mqtt_client_subscribe_single(e->client, _down.c_str(), 1);
      break;
    case MQTT_EVENT_SUBSCRIBED:
      _open = true;
      break;
    case MQTT_EVENT_DATA: {
      std::lock_guard<std::mutex> g(_mu);
      if (e->current_data_offset == 0) _partial.clear();
      _partial.append(e->data, e->data_len);
      if (e->current_data_offset + e->data_len >= e->total_data_len) {
        _inbox.push_back(_partial);
        _partial.clear();
      }
      break;
    }
    case MQTT_EVENT_ERROR:
      if (e->error_handle && e->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
        int status = 401;  // not authorized, bad username or password, identifier rejected
        if (e->error_handle->connect_return_code == MQTT_CONNECTION_REFUSE_SERVER_UNAVAILABLE) status = 503;
        std::lock_guard<std::mutex> g(_mu);
        _refusedStatus = status;
      }
      break;
    case MQTT_EVENT_DISCONNECTED: {
      bool wasActive = _active;
      _open = false;
      _active = false;
      if (_closing || !wasActive) break;
      std::lock_guard<std::mutex> g(_mu);
      _disconnected = true;
      break;
    }
    default:
      break;
  }
}

#endif  // ARDUINO_ARCH_ESP32

#endif  // EDGE_WITH_JSON

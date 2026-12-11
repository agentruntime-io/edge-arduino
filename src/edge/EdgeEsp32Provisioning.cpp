// AgentRuntime Edge device library - ESP32 key store (NVS) and HTTPS client for provisioning.
// SPDX-License-Identifier: MIT
#if defined(ARDUINO_ARCH_ESP32)

#include "EdgeEsp32Provisioning.h"

#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>

#include "EdgeRootCA.h"

static const char* slotName(EdgeKeyStore::Slot slot) { return slot == EdgeKeyStore::Next ? "key_next" : "key"; }

bool EdgeNvsKeyStore::load(Slot slot, std::string& key) {
  Preferences p;
  if (!p.begin(_ns, true)) return false;  // read-only; fails when the namespace does not exist yet
  bool ok = false;
  if (p.isKey(slotName(slot))) {
    String v = p.getString(slotName(slot), "");
    if (v.length() > 0) {
      key = v.c_str();
      ok = true;
    }
  }
  p.end();
  return ok;
}

bool EdgeNvsKeyStore::save(Slot slot, const char* key) {
  if (!key || !*key) return false;
  Preferences p;
  if (!p.begin(_ns, false)) return false;
  size_t n = p.putString(slotName(slot), key);  // nvs_set_str + nvs_commit
  p.end();
  return n == strlen(key);
}

bool EdgeNvsKeyStore::erase(Slot slot) {
  Preferences p;
  if (!p.begin(_ns, false)) return false;
  if (p.isKey(slotName(slot))) p.remove(slotName(slot));
  bool gone = !p.isKey(slotName(slot));
  p.end();
  return gone;
}

bool EdgeEsp32Http::postJson(const char* host, uint16_t port, const char* path, const char* authorization,
                             const char* body, int& status, std::string& response) {
  WiFiClientSecure secure;
  WiFiClient plain;
  HTTPClient http;
  http.setTimeout(_timeoutMs);
  http.setConnectTimeout(_timeoutMs);
  http.setReuse(false);
  bool begun;
  if (_tls) {
    secure.setCACert(_ca ? _ca : EDGE_ROOT_CA_PEM);
    begun = http.begin(secure, host, port, path, true);
  } else {
    begun = http.begin(plain, host, port, path, false);
  }
  if (!begun) return false;
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Authorization", authorization);
  int code = http.POST((uint8_t*)body, strlen(body));
  if (code <= 0) {  // HTTPC_ERROR_*: no answer
    http.end();
    return false;
  }
  status = code;
  String s = http.getString();
  response = s.c_str();
  http.end();
  return true;
}

std::string edgeEsp32HardwareId() {
  uint64_t mac = ESP.getEfuseMac();  // byte 0 of the MAC is the lowest byte
  char out[18];
  snprintf(out, sizeof out, "%02X:%02X:%02X:%02X:%02X:%02X", (unsigned)(mac & 0xff), (unsigned)((mac >> 8) & 0xff),
           (unsigned)((mac >> 16) & 0xff), (unsigned)((mac >> 24) & 0xff), (unsigned)((mac >> 32) & 0xff),
           (unsigned)((mac >> 40) & 0xff));
  return out;
}

#endif  // ARDUINO_ARCH_ESP32

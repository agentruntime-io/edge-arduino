// AgentRuntime Edge device library - one HTTPS request, for provisioning.
// SPDX-License-Identifier: MIT
//
// Provisioning (POST /v1/edge/provision on the router) is a plain HTTPS request before the WebSocket exists. The ESP32
// implementation is EdgeEsp32Http (EdgeEsp32Provisioning.h): WiFiClientSecure with the same pinned roots as the
// WebSocket. A port implements this with its own TLS client.
#pragma once

#include <stdint.h>

#include <string>

class EdgeHttpClient {
 public:
  virtual ~EdgeHttpClient() {}
  // POST `body` (JSON) to https://host:port/path with the header "Authorization: <authorization>". On an answer, set
  // `status` to the HTTP status and `response` to the body (at most 4 KB is enough) and return true. Return false
  // when no answer came (DNS, TCP, TLS, timeout): the caller retries later.
  virtual bool postJson(const char* host, uint16_t port, const char* path, const char* authorization, const char* body,
                        int& status, std::string& response) = 0;
};

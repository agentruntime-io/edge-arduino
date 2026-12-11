#include "HostMqttTransport.h"

#include <stdio.h>
#include <string.h>

#include <chrono>
#include <random>

#include "edge/EdgeClient.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define SOCK_INVALID INVALID_SOCKET
#define closesock closesocket
static bool wouldBlock() { return WSAGetLastError() == WSAEWOULDBLOCK; }
static void setNonBlocking(sock_t s) {
  u_long on = 1;
  ioctlsocket(s, FIONBIO, &on);
}
#else
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int sock_t;
#define SOCK_INVALID (-1)
#define closesock ::close
static bool wouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK; }
static void setNonBlocking(sock_t s) { fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK); }
#endif

namespace {
const auto kStart = std::chrono::steady_clock::now();
std::mt19937& rng() {
  static std::mt19937 g{std::random_device{}()};
  return g;
}
const uint8_t kConnect = 0x10, kConnack = 0x20, kPublish = 0x30, kPuback = 0x40, kSubscribe = 0x82, kSuback = 0x90,
              kPingreq = 0xC0, kPingresp = 0xD0, kDisconnect = 0xE0;

void putU16(std::string& s, uint16_t v) {
  s += (char)(v >> 8);
  s += (char)(v & 0xFF);
}
void putStr(std::string& s, const std::string& v) {
  putU16(s, (uint16_t)v.size());
  s += v;
}
std::string varint(size_t n) {
  std::string o;
  do {
    uint8_t b = n % 128;
    n /= 128;
    if (n) b |= 0x80;
    o += (char)b;
  } while (n);
  return o;
}
// Parses one packet from the front of buf: header, body and how many bytes it used; 0 when incomplete.
size_t parsePacket(const std::string& buf, uint8_t& header, std::string& body) {
  if (buf.size() < 2) return 0;
  size_t len = 0, mult = 1, i = 1;
  for (;; ++i) {
    if (i >= buf.size() || i > 4) return 0;
    uint8_t b = (uint8_t)buf[i];
    len += (b & 127) * mult;
    mult *= 128;
    if (!(b & 128)) break;
  }
  size_t start = i + 1;
  if (buf.size() < start + len) return 0;
  header = (uint8_t)buf[0];
  body = buf.substr(start, len);
  return start + len;
}
}  // namespace

HostMqttTransport::HostMqttTransport() {
#ifdef _WIN32
  WSADATA w;
  WSAStartup(MAKEWORD(2, 2), &w);
#endif
}

HostMqttTransport::~HostMqttTransport() { close(); }

uint32_t HostMqttTransport::millis() {
  return (uint32_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - kStart).count();
}

uint32_t HostMqttTransport::random32() { return rng()(); }

void HostMqttTransport::fail(int status) {
  if (_sock != -1) closesock((sock_t)_sock);
  _sock = -1;
  _open = _connected = false;
  _rx.clear();
  _pendingStatus = status;
}

bool HostMqttTransport::connect(const char* host, uint16_t port, const char*, const char* auth) {
  close();
  _pendingStatus = -1;
  std::string key = auth ? auth : "";
  if (key.compare(0, 7, "Bearer ") == 0) key.erase(0, 7);
  std::string clientId = EdgeProtocol::endpointIdFromKey(key);
  if (clientId.empty()) return false;
  _up = "edge/v1/" + clientId + "/up";
  _down = "edge/v1/" + clientId + "/down";

  char portStr[8];
  snprintf(portStr, sizeof portStr, "%u", port);
  addrinfo hints{}, *res = nullptr;
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  if (getaddrinfo(host, portStr, &hints, &res) != 0 || !res) {
    fail(0);
    return true;
  }
  sock_t s = SOCK_INVALID;
  for (addrinfo* a = res; a; a = a->ai_next) {
    s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
    if (s == SOCK_INVALID) continue;
    if (::connect(s, a->ai_addr, (int)a->ai_addrlen) == 0) break;
    closesock(s);
    s = SOCK_INVALID;
  }
  freeaddrinfo(res);
  if (s == SOCK_INVALID) {
    fail(0);
    return true;
  }
  int one = 1;
  setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof one);
  _sock = (intptr_t)s;

  // CONNECT, MQTT 3.1.1: clean session, username and password; client id = endpoint id, password = key.
  std::string body;
  putStr(body, "MQTT");
  body += (char)4;
  body += (char)(0x80 | 0x40 | 0x02);
  putU16(body, _keepalive);
  putStr(body, clientId);
  putStr(body, clientId);
  putStr(body, key);
  if (!sendPacket(kConnect, body)) {
    fail(0);
    return true;
  }
  uint8_t h;
  std::string ack;
  if (!readPacketBlocking(h, ack) || (h & 0xF0) != kConnack || ack.size() < 2) {
    fail(0);
    return true;
  }
  uint8_t rc = (uint8_t)ack[1];
  if (rc != 0) {
    fail(rc == 3 ? 503 : 401);  // 3 server unavailable; 2 identifier rejected, 4 and 5 not authorized
    return true;
  }
  _connected = true;
  std::string sub;
  putU16(sub, _nextId++);
  putStr(sub, _down);
  sub += (char)1;  // QoS 1
  if (!sendPacket(kSubscribe, sub)) {
    fail(0);
    return true;
  }
  setNonBlocking(s);
  return true;  // open once the SUBACK arrives (poll)
}

bool HostMqttTransport::readPacketBlocking(uint8_t& header, std::string& body) {
  char buf[1024];
  for (;;) {
    size_t used = parsePacket(_rx, header, body);
    if (used) {
      _rx.erase(0, used);
      return true;
    }
    int n = recv((sock_t)_sock, buf, sizeof buf, 0);
    if (n <= 0) return false;
    _rx.append(buf, n);
  }
}

bool HostMqttTransport::sendAll(const char* data, size_t len) {
  sock_t s = (sock_t)_sock;
  while (len > 0) {
    int n = send(s, data, (int)len, 0);
    if (n < 0) {
      if (wouldBlock()) continue;
      return false;
    }
    data += n;
    len -= n;
  }
  return true;
}

bool HostMqttTransport::sendPacket(uint8_t header, const std::string& body) {
  if (_sock == -1) return false;
  std::string p;
  p += (char)header;
  p += varint(body.size());
  p += body;
  _lastSend = millis();
  return sendAll(p.data(), p.size());
}

bool HostMqttTransport::sendText(const char* data, size_t len) {
  if (!_open) return false;
  std::string body;
  putStr(body, _up);
  if (_nextId == 0) _nextId = 1;
  putU16(body, _nextId++);
  body.append(data, len);
  if (!sendPacket(kPublish | 0x02, body)) {  // QoS 1, not retained
    fail(0);
    return false;
  }
  return true;
}

void HostMqttTransport::handlePacket(uint8_t header, const std::string& body) {
  switch (header & 0xF0) {
    case kSuback:
      if (body.size() >= 3 && (uint8_t)body[2] <= 1) _open = true;
      break;
    case kPublish: {
      if (body.size() < 2) return;
      size_t tlen = ((uint8_t)body[0] << 8) | (uint8_t)body[1];
      size_t at = 2 + tlen;
      uint8_t qos = (header >> 1) & 3;
      uint16_t id = 0;
      if (qos > 0) {
        if (body.size() < at + 2) return;
        id = (uint16_t)(((uint8_t)body[at] << 8) | (uint8_t)body[at + 1]);
        at += 2;
      }
      if (body.size() < at) return;
      if (qos > 0) {
        std::string ack;
        putU16(ack, id);
        sendPacket(kPuback, ack);
      }
      if (_onText) _onText(_textCtx, body.data() + at, body.size() - at);
      break;
    }
    case kPuback:
    case kPingresp:
    default:
      break;
  }
}

void HostMqttTransport::poll() {
  if (_pendingStatus >= 0) {
    int st = _pendingStatus;
    _pendingStatus = -1;
    if (_onDisc) _onDisc(_discCtx, st);
    return;
  }
  if (_sock == -1) return;
  char buf[4096];
  for (;;) {
    int n = recv((sock_t)_sock, buf, sizeof buf, 0);
    if (n > 0) {
      _rx.append(buf, n);
      continue;
    }
    if (n < 0 && wouldBlock()) break;
    // Closed by the server: deliver what arrived first (a close frame may come with the end of the stream).
    uint8_t h;
    std::string body;
    size_t used;
    while ((used = parsePacket(_rx, h, body)) != 0) {
      _rx.erase(0, used);
      handlePacket(h, body);
    }
    fail(0);
    _pendingStatus = -1;
    if (_onDisc) _onDisc(_discCtx, 0);
    return;
  }
  uint8_t h;
  std::string body;
  size_t used;
  while (_sock != -1 && (used = parsePacket(_rx, h, body)) != 0) {
    _rx.erase(0, used);
    handlePacket(h, body);
  }
  // Keepalive: a PINGREQ when nothing was sent for half the keepalive.
  if (_connected && _sock != -1 && millis() - _lastSend >= (uint32_t)_keepalive * 500u) sendPacket(kPingreq, "");
}

void HostMqttTransport::close() {
  if (_sock == -1) return;
  if (_connected) sendPacket(kDisconnect, "");
  closesock((sock_t)_sock);
  _sock = -1;
  _open = _connected = false;
  _rx.clear();
}

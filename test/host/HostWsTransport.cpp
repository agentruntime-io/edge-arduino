#include "HostWsTransport.h"

#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>

#include <chrono>
#include <random>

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
std::mt19937& rng() {
  static std::mt19937 g{std::random_device{}()};
  return g;
}
std::string base64(const uint8_t* p, size_t n) {
  static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string o;
  for (size_t i = 0; i < n; i += 3) {
    uint32_t v = p[i] << 16 | (i + 1 < n ? p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
    o += t[(v >> 18) & 63];
    o += t[(v >> 12) & 63];
    o += i + 1 < n ? t[(v >> 6) & 63] : '=';
    o += i + 2 < n ? t[v & 63] : '=';
  }
  return o;
}
const auto kStart = std::chrono::steady_clock::now();
}  // namespace

HostWsTransport::HostWsTransport() {
#ifdef _WIN32
  WSADATA w;
  WSAStartup(MAKEWORD(2, 2), &w);
#endif
}

HostWsTransport::~HostWsTransport() { close(); }

uint32_t HostWsTransport::millis() {
  return (uint32_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - kStart).count();
}

uint32_t HostWsTransport::random32() { return rng()(); }

void HostWsTransport::fail(int status) {
  close();
  _pendingStatus = status;
}

bool HostWsTransport::connect(const char* host, uint16_t port, const char* path, const char* auth) {
  close();
  _pendingStatus = -1;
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

  uint8_t nonce[16];
  for (auto& b : nonce) b = (uint8_t)rng()();
  std::string req = std::string("GET ") + path + " HTTP/1.1\r\nHost: " + host + ":" + portStr +
                    "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: " +
                    base64(nonce, 16) + "\r\nAuthorization: " + auth + "\r\n\r\n";
  if (!sendAll(req.data(), req.size())) {
    fail(0);
    return true;
  }
  // Read the response head (blocking; the conformance server answers at once).
  std::string head;
  char buf[1024];
  while (head.find("\r\n\r\n") == std::string::npos) {
    int n = recv(s, buf, sizeof buf, 0);
    if (n <= 0) {
      fail(0);
      return true;
    }
    head.append(buf, n);
    if (head.size() > 16384) {
      fail(0);
      return true;
    }
  }
  int status = 0;
  sscanf(head.c_str(), "HTTP/1.%*d %d", &status);
  if (status != 101) {
    // A draining router answers 503 with Retry-After (seconds).
    _retryAfterMs = 0;
    std::string lower = head;
    for (auto& ch : lower) ch = (char)tolower((unsigned char)ch);
    size_t at = lower.find("\r\nretry-after:");
    if (at != std::string::npos) _retryAfterMs = (uint32_t)atoi(head.c_str() + at + 14) * 1000u;
    fail(status);
    return true;
  }
  _rx = head.substr(head.find("\r\n\r\n") + 4);
  setNonBlocking(s);
  _open = true;
  return true;
}

bool HostWsTransport::sendAll(const char* data, size_t len) {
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

bool HostWsTransport::sendFrame(uint8_t opcode, const char* data, size_t len) {
  if (_sock == -1) return false;
  std::string f;
  f += (char)(0x80 | opcode);
  if (len < 126) {
    f += (char)(0x80 | len);
  } else if (len < 65536) {
    f += (char)(0x80 | 126);
    f += (char)(len >> 8);
    f += (char)(len & 0xFF);
  } else {
    f += (char)(0x80 | 127);
    for (int i = 7; i >= 0; --i) f += (char)((uint64_t)len >> (8 * i));
  }
  uint8_t mask[4];
  for (auto& b : mask) b = (uint8_t)rng()();
  f.append((const char*)mask, 4);
  for (size_t i = 0; i < len; ++i) f += (char)(data[i] ^ mask[i % 4]);
  return sendAll(f.data(), f.size());
}

bool HostWsTransport::sendText(const char* data, size_t len) { return _open && sendFrame(0x1, data, len); }

bool HostWsTransport::sendBinary(const uint8_t* data, size_t len) {
  return _open && sendFrame(0x2, reinterpret_cast<const char*>(data), len);
}

void HostWsTransport::close() {
  if (_sock != -1) closesock((sock_t)_sock);
  _sock = -1;
  _open = false;
  _rx.clear();
  _fragments.clear();
}

void HostWsTransport::poll() {
  if (_pendingStatus >= 0) {
    int st = _pendingStatus;
    _pendingStatus = -1;
    if (_onDisc) _onDisc(_discCtx, st);
    return;
  }
  if (!_open) return;
  char buf[8192];
  bool ended = false;  // the server hung up or the socket failed
  for (;;) {
    int n = recv((sock_t)_sock, buf, sizeof buf, 0);
    if (n > 0) {
      _rx.append(buf, n);
      continue;
    }
    if (n < 0 && wouldBlock()) break;
    ended = true;
    break;
  }
  // Deliver every frame already read before reporting the hang-up: a server sends `close` and then drops the
  // socket, often in the same read.
  parseFrames();
  if (ended && _open) {
    close();
    if (_onDisc) _onDisc(_discCtx, 0);
  }
}

void HostWsTransport::deliver(uint8_t op, const std::string& payload) {
  if (op == 0x1 && _onText) _onText(_textCtx, payload.data(), payload.size());
  if (op == 0x2 && _onBin) _onBin(_binCtx, reinterpret_cast<const uint8_t*>(payload.data()), payload.size());
}

void HostWsTransport::parseFrames() {
  // Parse complete frames (server frames are not masked).
  for (;;) {
    if (!_open || _rx.size() < 2) return;
    const uint8_t* p = (const uint8_t*)_rx.data();
    bool fin = p[0] & 0x80;
    uint8_t op = p[0] & 0x0F;
    uint64_t len = p[1] & 0x7F;
    size_t hdr = 2;
    if (len == 126) {
      if (_rx.size() < 4) return;
      len = (p[2] << 8) | p[3];
      hdr = 4;
    } else if (len == 127) {
      if (_rx.size() < 10) return;
      len = 0;
      for (int i = 0; i < 8; ++i) len = (len << 8) | p[2 + i];
      hdr = 10;
    }
    if (p[1] & 0x80) hdr += 4;  // a masked server frame would be a protocol error; skip the key
    if (_rx.size() < hdr + len) return;
    std::string payload = _rx.substr(hdr, (size_t)len);
    _rx.erase(0, hdr + (size_t)len);
    switch (op) {
      case 0x1:
      case 0x2:
        if (fin) {
          deliver(op, payload);
        } else {
          _fragments = payload;
          _fragOp = op;
        }
        break;
      case 0x0:
        _fragments += payload;
        if (fin) {
          std::string whole;
          whole.swap(_fragments);
          deliver(_fragOp, whole);
        }
        break;
      case 0x8:
        sendFrame(0x8, payload.data(), payload.size() >= 2 ? 2 : 0);
        close();
        if (_onDisc) _onDisc(_discCtx, 0);
        return;
      case 0x9:
        sendFrame(0xA, payload.data(), payload.size());
        break;
      default:
        break;
    }
    if (!_open) return;
  }
}

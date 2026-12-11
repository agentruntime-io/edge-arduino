#include "HostOtaPlatform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define SOCK_INVALID INVALID_SOCKET
#define closesock closesocket
#else
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int sock_t;
#define SOCK_INVALID (-1)
#define closesock ::close
#endif

HostOtaPlatform::HostOtaPlatform(const std::string& dir) : _dir(dir) {
#ifdef _WIN32
  WSADATA w;
  WSAStartup(MAKEWORD(2, 2), &w);
#endif
  std::string boot;
  _running = load("boot", boot) ? boot : "app0";  // power on into the boot partition
}

HostOtaPlatform::~HostOtaPlatform() {
  httpClose();
  abortImage();
}

bool HostOtaPlatform::writeFile(const std::string& name, const std::string& value) {
  std::string tmp = file(name) + ".tmp";
  FILE* f = fopen(tmp.c_str(), "wb");
  if (!f) return false;
  bool ok = fwrite(value.data(), 1, value.size(), f) == value.size();
  ok = fflush(f) == 0 && ok;
  fclose(f);
  if (!ok) return false;
  remove(file(name).c_str());
  return rename(tmp.c_str(), file(name).c_str()) == 0;
}

bool HostOtaPlatform::load(const char* key, std::string& value) {
  std::string name = std::string(key) == "boot" ? "boot" : std::string("kv_") + key;
  FILE* f = fopen(file(name).c_str(), "rb");
  if (!f) return false;
  value.clear();
  char buf[1024];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) value.append(buf, n);
  fclose(f);
  return true;
}

bool HostOtaPlatform::save(const char* key, const std::string& value) { return writeFile(std::string("kv_") + key, value); }

bool HostOtaPlatform::erase(const char* key) {
  remove(file(std::string("kv_") + key).c_str());
  return true;
}

bool HostOtaPlatform::beginImage(uint32_t size) {
  abortImage();
  if (size > slotBytes()) return false;
  _image = fopen(file("slot_" + updateSlot() + ".bin").c_str(), "wb");
  return _image != nullptr;
}

bool HostOtaPlatform::writeImage(const uint8_t* data, size_t len) {
  return _image && fwrite(data, 1, len, static_cast<FILE*>(_image)) == len;
}

bool HostOtaPlatform::endImage() {
  if (!_image) return false;
  bool ok = fclose(static_cast<FILE*>(_image)) == 0;
  _image = nullptr;
  return ok;
}

void HostOtaPlatform::abortImage() {
  if (!_image) return;
  fclose(static_cast<FILE*>(_image));
  _image = nullptr;
  remove(file("slot_" + updateSlot() + ".bin").c_str());
}

bool HostOtaPlatform::activateImage() { return writeFile("boot", updateSlot()); }

void HostOtaPlatform::rollback(const std::string& previousSlot) {
  writeFile("boot", previousSlot);
  restartRequested = true;
}

static std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)tolower(c); });
  return s;
}

bool HostOtaPlatform::httpOpen(const char* host, uint16_t port, const char* path, const char* authorization,
                               uint32_t from, EdgeOtaHttpAnswer& answer) {
  httpClose();
  char portStr[8];
  snprintf(portStr, sizeof portStr, "%u", port);
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* res = nullptr;
  if (getaddrinfo(host, portStr, &hints, &res) != 0 || !res) return false;
  sock_t s = SOCK_INVALID;
  for (addrinfo* a = res; a; a = a->ai_next) {
    s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
    if (s == SOCK_INVALID) continue;
    if (::connect(s, a->ai_addr, (int)a->ai_addrlen) == 0) break;
    closesock(s);
    s = SOCK_INVALID;
  }
  freeaddrinfo(res);
  if (s == SOCK_INVALID) return false;
  std::string req = std::string("GET ") + path + " HTTP/1.1\r\nHost: " + host + ":" + portStr +
                    "\r\nAuthorization: " + authorization + "\r\nConnection: close\r\n";
  if (from > 0) req += "Range: bytes=" + std::to_string(from) + "-\r\n";
  req += "\r\n";
  if (send(s, req.data(), (int)req.size(), 0) != (int)req.size()) {
    closesock(s);
    return false;
  }
  std::string in;
  char buf[2048];
  size_t head;
  while ((head = in.find("\r\n\r\n")) == std::string::npos) {
    int n = recv(s, buf, sizeof buf, 0);
    if (n <= 0 || in.size() > 16384) {
      closesock(s);
      return false;
    }
    in.append(buf, (size_t)n);
  }
  if (in.compare(0, 5, "HTTP/") != 0) {
    closesock(s);
    return false;
  }
  answer.status = atoi(in.c_str() + in.find(' ') + 1);
  std::string headers = in.substr(0, head + 2);
  size_t at = 0;
  while ((at = headers.find("\r\n", at)) != std::string::npos) {
    at += 2;
    size_t end = headers.find("\r\n", at);
    if (end == std::string::npos) break;
    std::string line = headers.substr(at, end - at);
    size_t colon = line.find(':');
    if (colon == std::string::npos) continue;
    std::string name = lower(line.substr(0, colon));
    std::string value = line.substr(colon + 1);
    while (!value.empty() && value[0] == ' ') value.erase(0, 1);
    if (name == "content-length") answer.contentLength = atoll(value.c_str());
    if (name == "content-range" && value.compare(0, 6, "bytes ") == 0) answer.rangeStart = atoll(value.c_str() + 6);
    if (name == "x-firmware-sha256") answer.sha256 = lower(value);
  }
  _pending = in.substr(head + 4);
  _sock = (long long)s;
  return true;
}

int HostOtaPlatform::httpRead(uint8_t* buf, size_t max) {
  if (!_pending.empty()) {
    size_t n = max < _pending.size() ? max : _pending.size();
    memcpy(buf, _pending.data(), n);
    _pending.erase(0, n);
    return (int)n;
  }
  if (_sock < 0) return -1;
  sock_t s = (sock_t)_sock;
  fd_set rd;
  FD_ZERO(&rd);
  FD_SET(s, &rd);
  timeval tv{0, 20000};
  if (select((int)s + 1, &rd, nullptr, nullptr, &tv) <= 0) return 0;
  int n = recv(s, reinterpret_cast<char*>(buf), (int)max, 0);
  return n > 0 ? n : -1;
}

void HostOtaPlatform::httpClose() {
  if (_sock >= 0) closesock((sock_t)_sock);
  _sock = -1;
  _pending.clear();
}

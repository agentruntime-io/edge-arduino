#include "HostHttpClient.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define SOCK_INVALID INVALID_SOCKET
#define closesock closesocket
#else
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int sock_t;
#define SOCK_INVALID (-1)
#define closesock ::close
#endif

HostHttpClient::HostHttpClient() {
#ifdef _WIN32
  WSADATA w;
  WSAStartup(MAKEWORD(2, 2), &w);
#endif
}

bool HostHttpClient::postJson(const char* host, uint16_t port, const char* path, const char* authorization,
                              const char* body, int& status, std::string& response) {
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
  std::string req = std::string("POST ") + path + " HTTP/1.1\r\nHost: " + host + ":" + portStr +
                    "\r\nContent-Type: application/json\r\nAuthorization: " + authorization +
                    "\r\nConnection: close\r\nContent-Length: " + std::to_string(strlen(body)) + "\r\n\r\n" + body;
  size_t off = 0;
  while (off < req.size()) {
    int n = send(s, req.data() + off, (int)(req.size() - off), 0);
    if (n <= 0) {
      closesock(s);
      return false;
    }
    off += (size_t)n;
  }
  std::string in;
  char buf[2048];
  for (;;) {
    int n = recv(s, buf, sizeof buf, 0);
    if (n <= 0) break;
    in.append(buf, (size_t)n);
    if (in.size() > 64 * 1024) break;
  }
  closesock(s);
  size_t head = in.find("\r\n\r\n");
  if (in.compare(0, 9, "HTTP/1.1 ") != 0 && in.compare(0, 9, "HTTP/1.0 ") != 0) return false;
  if (head == std::string::npos) return false;
  status = atoi(in.c_str() + 9);
  response = in.substr(head + 4);
  return status > 0;
}

bool HostFileKeyStore::load(Slot slot, std::string& key) {
  FILE* f = fopen(file(slot).c_str(), "rb");
  if (!f) return false;
  char buf[512];
  size_t n = fread(buf, 1, sizeof buf - 1, f);
  fclose(f);
  buf[n] = 0;
  key = buf;
  while (!key.empty() && (key.back() == '\n' || key.back() == '\r')) key.pop_back();
  return !key.empty();
}

bool HostFileKeyStore::save(Slot slot, const char* key) {
  if (!key || !*key) return false;
  std::string tmp = file(slot) + ".tmp";
  FILE* f = fopen(tmp.c_str(), "wb");
  if (!f) return false;
  bool ok = fputs(key, f) >= 0;
  ok = fflush(f) == 0 && ok;
  fclose(f);
  if (!ok) return false;
  remove(file(slot).c_str());  // Windows rename does not replace
  return rename(tmp.c_str(), file(slot).c_str()) == 0;
}

bool HostFileKeyStore::erase(Slot slot) {
  remove(file(slot).c_str());
  FILE* f = fopen(file(slot).c_str(), "rb");
  if (f) {
    fclose(f);
    return false;
  }
  return true;
}

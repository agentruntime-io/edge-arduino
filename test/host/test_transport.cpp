// Socket-level test of HostWsTransport with the protocol core: a server that sends `close` `revoked` and hangs up
// at once must still stop the client (the frame and the hang-up often arrive in the same read).
// Build and run: scripts/run-host-tests.sh
#include <stdio.h>
#include <string.h>

#include <chrono>
#include <string>
#include <thread>

#include "HostWsTransport.h"
#include "edge/EdgeClient.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define closesock closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int sock_t;
#define closesock ::close
#endif

static void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// Accepts one connection, completes the handshake, waits for the client's hello, then writes a `close` `revoked`
// text frame, a WebSocket close frame and hangs up, all at once. Further connections are accepted and counted.
struct OneShotServer {
  sock_t listener;
  uint16_t port = 0;
  int connections = 0;
  std::thread th;

  OneShotServer() {
#ifdef _WIN32
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
#endif
    listener = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    bind(listener, (sockaddr*)&a, sizeof a);
    listen(listener, 4);
    socklen_t len = sizeof a;
    getsockname(listener, (sockaddr*)&a, &len);
    port = ntohs(a.sin_port);
    th = std::thread([this] { serve(); });
  }
  ~OneShotServer() {
    closesock(listener);
    if (th.joinable()) th.join();
  }
  static std::string textFrame(const std::string& s) {
    std::string f;
    f += (char)0x81;
    f += (char)s.size();  // < 126 bytes
    return f + s;
  }
  void serve() {
    for (;;) {
      sock_t c = accept(listener, nullptr, nullptr);
      if (c == (sock_t)-1 || c == (sock_t)~0) return;
      ++connections;
      if (connections > 1) {  // a reconnect: the bug
        closesock(c);
        continue;
      }
      std::string in;
      char buf[2048];
      while (in.find("\r\n\r\n") == std::string::npos) {
        int n = recv(c, buf, sizeof buf, 0);
        if (n <= 0) break;
        in.append(buf, n);
      }
      std::string resp = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                         "Sec-WebSocket-Accept: x\r\n\r\n";
      send(c, resp.data(), (int)resp.size(), 0);
      recv(c, buf, sizeof buf, 0);  // the hello frame
      std::string out = textFrame(R"({"v":2,"type":"close","reason":"revoked"})");
      out += std::string("\x88\x02\x03\xe8", 4);  // close frame, code 1000
      send(c, out.data(), (int)out.size(), 0);
      closesock(c);
    }
  }
};

int main() {
  int failed = 0;
  OneShotServer srv;
  HostWsTransport t;
  EdgeClient edge(t);
  edge.device("relay1").event("button_pressed");
  edge.begin("are_ep_t_k", "127.0.0.1", srv.port);
  // Slow loop: the frames and the hang-up are both waiting by the time the transport reads.
  for (int i = 0; i < 40 && !edge.stopped(); ++i) {
    edge.loop();
    sleepMs(150);
  }
  for (int i = 0; i < 40; ++i) {  // give a wrong reconnect (1-2 s backoff) the chance to happen
    edge.loop();
    sleepMs(100);
  }
  if (!edge.stopped() || strcmp(edge.lastError(), "revoked") != 0) {
    printf("FAIL close_then_hangup_stops_client: stopped=%d lastError=%s\n", edge.stopped(), edge.lastError());
    ++failed;
  } else {
    printf("PASS close_then_hangup_stops_client\n");
  }
  if (srv.connections != 1) {
    printf("FAIL no_reconnect_after_revoked: %d connections\n", srv.connections);
    ++failed;
  } else {
    printf("PASS no_reconnect_after_revoked\n");
  }
  return failed ? 1 : 0;
}

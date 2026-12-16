// The host conformance client's demo device, written once against the sketch API. host_client.cpp includes it after the
// full build's header and host_lite.cpp after the Lite core: the same source runs on both builds.
// relay1 with set_relay, the button_pressed event, its state and desired state. After every welcome it reports its
// state and presses the button once; after the first welcome it also sends a burst of 100 events. With
// --compact-checks it adds resource "types" (echo, mixed, big). With --profile N it announces the profile instead of
// the capability document and gives the profile's commands their handlers.
#pragma once

#include <stdio.h>

#include <chrono>
#include <string>
#include <thread>

#include "host_device.h"
#include "profile_901.h"

namespace {

namespace P = Conformance901;

bool g_relay = false;
bool g_dynamic = false;
bool g_ready = false;

bool setRelay(const EdgeArgs& a, EdgeResult& r) {
  g_relay = a.getBool("on");  // set, not toggle: safe to repeat
  r.set("relay", g_relay);
  printf("[client] set_relay on=%s\n", g_relay ? "true" : "false");
  return true;
}

bool applyDesired(const EdgeArgs& d, EdgeResult&) {
  if (d.has("relay")) g_relay = d.getBool("relay");  // apply; the library then reports it
  printf("[client] desired relay=%s\n", g_relay ? "true" : "false");
  return true;
}

// echo: every field back, each read and written with its type. A missing b (required) is refused invalid_args by the
// library before this runs. In a device described in the sketch, bytes are base64 text and enums their value's text.
bool echo(const EdgeArgs& a, EdgeResult& r) {
  for (const EdgeFieldSpec& f : P::detail::kR1C1Fields) {
    const char* n = f.name;
    if (!a.has(n)) continue;
    switch (f.type) {
      case EdgeT_Bool:
        r.set(n, a.getBool(n));
        break;
      case EdgeT_Int:
      case EdgeT_I8:
      case EdgeT_I16:
      case EdgeT_I32:
      case EdgeT_I64:
        r.set(n, (long long)a.getInt(n));
        break;
      case EdgeT_Uint:
      case EdgeT_U8:
      case EdgeT_U16:
      case EdgeT_U32:
      case EdgeT_U64:
        r.set(n, (unsigned long long)a.getUint(n));
        break;
      case EdgeT_Float:
      case EdgeT_F32:
      case EdgeT_F64:
        r.set(n, a.getFloat(n));
        break;
      case EdgeT_Str:
        r.set(n, a.getString(n));
        break;
      case EdgeT_Bytes: {
        EdgeStr b = a.getBytes(n);
        if (g_dynamic) r.set(n, b);
        else r.setBytes(n, (const uint8_t*)b.p, b.len);
        break;
      }
      case EdgeT_Enum:
        if (g_dynamic) r.set(n, a.getString(n));
        else r.setEnum(n, (uint8_t)a.getEnum(n));
        break;
      case EdgeT_Array:
        r.set(n, a.array(n));
        break;
      case EdgeT_Object:
        r.set(n, a.object(n));
        break;
      default:  // any
        if (a.has(n)) r.set(n, a.value(n));
    }
  }
  return true;
}

// mixed: the declared n and an undeclared field (a name next to field numbers with the profile).
bool mixed(const EdgeArgs&, EdgeResult& r) {
  r.set("n", 1);
  r.set("note", "mixed");
  return true;
}

// big: `bytes` characters, larger than any frame, in pieces of 32 KB: the library answers result_truncated.
bool big(const EdgeArgs& a, EdgeResult& r) {
  static const char* const kNames[] = {"data", "data_2", "data_3", "data_4", "data_5", "data_6", "data_7", "data_8"};
  size_t left = (size_t)a.getUint("bytes");
  for (const char* name : kNames) {
    size_t n = left < 32768 ? left : 32768;
    if (n) r.set(name, std::string(n, 'x').c_str());
    left -= n;
  }
  return true;
}

// Declares the device, then runs it with `start` (begin or beginProvisioned). Returns the process exit code.
template <class Start>
int runDemo(EdgeClient& edge, const HostClientOptions& o, Start startClient) {
  edge.setLogger([](const char* line) { printf("[client] %s\n", line); });
  edge.onStatus([](EdgeStatus s, const char* detail) {
    printf("[client] status %s %s\n", edgeStatusName(s), detail);
    if (s == EdgeStatus::Ready) g_ready = true;
  });
  if (o.maxRx > 0) edge.setMaxRx((uint16_t)(o.maxRx > 0xFFFF ? 0xFFFF : o.maxRx));

  static EdgeProfileRef profile = P::kProfile;
  g_dynamic = o.profile == 0;
  if (!g_dynamic) {
    // 901 is the server's test profile; any other number goes with the same table and the hash given (or zeros).
    if (o.profile != 901) {
      profile.number = (uint32_t)o.profile;
      for (uint8_t& b : profile.hash) b = 0;
    }
    if (o.profile == 902) parseHash8(P::kHash902, profile.hash);
    if (!o.profileHash.empty() && !parseHash8(o.profileHash, profile.hash)) {
      printf("[client] --profile-hash wants 16 hex characters\n");
      return 2;
    }
    edge.useProfile(profile);
    edge.onCommand(P::kRelay1, P::kSetRelay, setRelay);
    edge.onDesired(P::kRelay1, applyDesired);
    if (o.compactChecks) {
      edge.onCommand(P::kTypes, P::kEcho, echo);
      edge.onCommand(P::kTypes, P::kMixed, mixed);
      edge.onCommand(P::kTypes, P::kBig, big);
    }
  } else {
    auto& relay = edge.device("relay1", "Living room switch");
    relay.command("set_relay", HostSchemas::kSetRelay, "undoable", setRelay, "Turn the relay on or off");
    relay.event("button_pressed", HostSchemas::kButton);
    relay.state(HostSchemas::kRelayState);
    relay.onDesired(applyDesired);
    if (o.compactChecks) {
      auto& types = edge.device("types", "Codec check commands");
      types.command("echo", HostSchemas::kEcho, "read_only", echo);
      types.command("mixed", HostSchemas::kMixed, "read_only", mixed);
      types.command("big", HostSchemas::kBig, "read_only", big);
    }
  }
  startClient();

  int presses = 0;
  bool burstDone = !o.burst;
  auto start = std::chrono::steady_clock::now();
  while (!edge.stopped()) {
    edge.loop();
    if (g_ready) {
      g_ready = false;
      EdgeFields<24> state;
      state.set("relay", g_relay);
      edge.report(P::kRelay1, state);
      EdgeFields<24> press;
      press.set("count", ++presses);
      edge.emit(P::kRelay1, P::kButtonPressed, press);
      if (!burstDone) {
        burstDone = true;
        int kept = 0;
        for (int i = 0; i < 100; ++i) {
          press.set("count", ++presses);
          kept += edge.emit(P::kRelay1, P::kButtonPressed, press).ok() ? 1 : 0;
        }
        printf("[client] burst: %d of 100 events taken by the outbox (it keeps 64, dropping the oldest)\n", kept);
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (std::chrono::steady_clock::now() - start > std::chrono::seconds(o.seconds)) {
      printf("[client] stopped: time limit\n");
      return 0;
    }
  }
  printf("[client] stopped: %s\n", edge.lastError());
  return 0;
}

}  // namespace

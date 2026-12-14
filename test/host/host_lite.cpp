// The host conformance client's test device on the Lite build (compact codec, edge/lite/EdgeCore.h) over
// HostWsTransport: `host_client --codec compact`. The same device as the JSON path in host_client.cpp: relay1 with
// set_relay, the button_pressed event, its state and desired state; after every welcome it reports its state and
// presses the button once, and after the first welcome it bursts 100 events. With --compact-checks it adds resource
// "types" (echo, mixed, big). With --profile 901 it announces conformance profile 901 (profile_901.h) instead of the
// capability document. Lite keeps no journal, so the reliability device (--reliability) is not here.
//
// The Lite settings below are part of the Lite class name (spec 6.5 S6). Only this file includes the Lite core, so
// the whole binary sees one set of values.
#define EDGE_LITE_MAX_RESOURCES 4
#define EDGE_LITE_MAX_COMMANDS 16
#define EDGE_LITE_MAX_EVENTS 16
#define EDGE_LITE_MAX_RX 8192
#define EDGE_LITE_TX 4096
#define EDGE_LITE_OUTBOX_RECORDS 64
#define EDGE_LITE_RECORD_BYTES 48
#define EDGE_LITE_ANSWERS 32
#define EDGE_LITE_RESULT_INLINE 24
#define EDGE_LITE_RESULT_BYTES 1024
#define EDGE_LITE_STATE_BYTES 48
#define EDGE_LOG_LEVEL 4

#include <stdio.h>
#include <string.h>

#include <chrono>
#include <string>
#include <thread>

#include "HostWsTransport.h"
#include "edge/lite/EdgeCore.h"
#include "host_device.h"
#include "profile_901.h"

#ifdef ARDUINOJSON_VERSION
#error "the Lite device must not include ArduinoJson"
#endif

namespace {

namespace P = Conformance901;

bool g_relay = false;
bool g_dynamic = false;
bool g_ready = false;

const char* statusName(EdgeLiteStatus s) {
  switch (s) {
    case EdgeLiteStatus::Connecting:
      return "connecting";
    case EdgeLiteStatus::Connected:
      return "connected";
    case EdgeLiteStatus::Ready:
      return "ready";
    case EdgeLiteStatus::Disconnected:
      return "disconnected";
    case EdgeLiteStatus::Unauthorized:
      return "unauthorized";
    case EdgeLiteStatus::Unavailable:
      return "unavailable";
    case EdgeLiteStatus::Revoked:
      return "revoked";
    case EdgeLiteStatus::InvalidCapabilities:
      return "invalid_capabilities";
    case EdgeLiteStatus::ProfileRefused:
      return "profile_refused";
    case EdgeLiteStatus::Asleep:
      return "asleep";
  }
  return "?";
}

bool setRelay(const EdgeArgs& a, EdgeResult& r) {
  g_relay = a.getBool("on");  // set, not toggle: safe to repeat
  r.set("relay", g_relay);
  printf("[client] set_relay on=%s\n", g_relay ? "true" : "false");
  return true;
}

bool applyDesired(const EdgeArgs& d, EdgeResult& state) {
  if (d.has("relay")) g_relay = d.getBool("relay");
  state.set("relay", g_relay);  // reported by the library
  printf("[client] desired relay=%s\n", g_relay ? "true" : "false");
  return true;
}

// echo: every field back. With the profile each field is read and written with its type (the nested ones, arr, obj
// and any, as CBOR items); in dynamic mode the fields are read by name in their JSON kinds.
bool echo(const EdgeArgs& a, EdgeResult& r) {
  char buf[256];
  auto copyRaw = [&](uint8_t n, const char* name) {
    const uint8_t* p;
    size_t len;
    if (name ? a.getRaw(name, &p, &len) : a.getRaw(n, &p, &len)) name ? r.setRaw(name, p, len) : r.setRaw(n, p, len);
  };
  if (!g_dynamic) {
    for (const EdgeFieldSpec& f : P::detail::kR1C1Fields) {
      if (!a.has(f.n)) continue;
      switch (f.type) {
        case EdgeT_Bool:
          r.set(f.n, a.getBool(f.n));
          break;
        case EdgeT_Int:
        case EdgeT_I8:
        case EdgeT_I16:
        case EdgeT_I32:
        case EdgeT_I64:
          r.set(f.n, (long long)a.getInt(f.n));
          break;
        case EdgeT_Uint:
        case EdgeT_U8:
        case EdgeT_U16:
        case EdgeT_U32:
        case EdgeT_U64:
          r.set(f.n, (unsigned long long)a.getUint(f.n));
          break;
        case EdgeT_Float:
        case EdgeT_F32:
        case EdgeT_F64:
          r.set(f.n, a.getFloat(f.n));
          break;
        case EdgeT_Str:
          r.set(f.n, a.getString(f.n).copy(buf, sizeof buf));
          break;
        case EdgeT_Bytes: {
          EdgeStr b = a.getBytes(f.n);
          r.setBytes(f.n, (const uint8_t*)b.p, b.len);
          break;
        }
        case EdgeT_Enum:
          r.setEnum(f.n, (uint8_t)a.getEnum(f.n));
          break;
        default:  // array, object, any
          copyRaw(f.n, nullptr);
          break;
      }
    }
    return true;
  }
  static const char* const kBools[] = {"b"};
  static const char* const kInts[] = {"i", "i8", "i16", "i32", "i64"};
  static const char* const kUints[] = {"u", "u8", "u16", "u32", "u64"};
  static const char* const kFloats[] = {"f", "f32", "f64"};
  static const char* const kStrings[] = {"s", "by", "e"};  // bytes are base64 text and enums their value in dynamic mode
  static const char* const kNested[] = {"arr", "obj", "any"};
  for (const char* n : kBools)
    if (a.has(n)) r.set(n, a.getBool(n));
  for (const char* n : kInts)
    if (a.has(n)) r.set(n, (long long)a.getInt(n));
  for (const char* n : kUints)
    if (a.has(n)) r.set(n, (unsigned long long)a.getUint(n));
  for (const char* n : kFloats)
    if (a.has(n)) r.set(n, a.getFloat(n));
  for (const char* n : kStrings)
    if (a.has(n)) r.set(n, a.getString(n).copy(buf, sizeof buf));
  for (const char* n : kNested) copyRaw(0, n);
  return true;
}

// mixed: the declared n and an undeclared field (a name key next to field numbers with the profile).
bool mixed(const EdgeArgs&, EdgeResult& r) {
  r.set("n", 1);
  r.set("note", "mixed");
  return true;
}

// big: a string of `bytes` characters, larger than any frame: the library answers result_truncated.
bool big(const EdgeArgs& a, EdgeResult& r) {
  std::string data((size_t)a.getUint("bytes"), 'x');
  r.set("data", data.c_str());
  return true;
}

}  // namespace

int runLite(const HostClientOptions& o) {
  if (o.reliability) {
    printf("[client] the Lite build keeps no journal: the reliability device (--reliability) runs on the full build "
           "only (--codec json)\n");
    return 0;
  }
  static HostWsTransport transport;
  static EdgeLite edge(transport);  // static: tens of KB with these settings
  edge.setFirmwareVersion("host-lite-1.0");
  edge.setLogger([](const char* line) { printf("[client] %s\n", line); });
  edge.onStatus([](EdgeLiteStatus s, uint8_t code) {
    printf("[client] status %s %u\n", statusName(s), (unsigned)code);
    if (s == EdgeLiteStatus::Ready) g_ready = true;
  });
  if (o.maxRx > 0) edge.setMaxRx((uint16_t)(o.maxRx > 0xFFFF ? 0xFFFF : o.maxRx));

  static EdgeProfileRef profile{0u, 1u, {0}};
  g_dynamic = o.profile == 0;
  if (!g_dynamic) {
    profile.number = (uint32_t)o.profile;
    if (o.profile == 901) {
      profile = P::kProfile;
    }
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
  printf("[client] Lite build, %s, max_rx %d\n", g_dynamic ? "dynamic description" : "profile", o.maxRx ? o.maxRx : EDGE_LITE_MAX_RX);
  edge.begin(o.key.c_str(), o.host.c_str(), (uint16_t)o.port);

  int presses = 0;
  bool burstDone = !o.burst;
  auto start = std::chrono::steady_clock::now();
  while (!edge.stopped()) {
    edge.loop();
    if (g_ready) {
      g_ready = false;
      EdgeFields<16> st;
      st.set("relay", g_relay);
      edge.report(P::kRelay1, st);
      EdgeFields<24> p;
      p.set("count", ++presses);
      edge.emit(P::kRelay1, P::kButtonPressed, p);
      if (!burstDone) {
        burstDone = true;
        int kept = 0;
        for (int i = 0; i < 100; ++i) {
          EdgeFields<24> b;
          b.set("count", ++presses);
          kept += edge.emit(P::kRelay1, P::kButtonPressed, b) == EdgeLiteEmit::BufferedVolatile ? 1 : 0;
        }
        printf("[client] burst: %d of 100 events buffered (the outbox keeps 64, dropping the oldest)\n", kept);
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (std::chrono::steady_clock::now() - start > std::chrono::seconds(o.seconds)) {
      printf("[client] stopped: time limit\n");
      return 0;
    }
    fflush(stdout);
  }
  printf("[client] stopped (revoked or refused for good)\n");
  return 0;
}

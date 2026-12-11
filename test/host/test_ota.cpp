// Host tests of over-the-air updates (EdgeOta*, Phase 5 part C): the shared manifest vectors (canonical, verify,
// device), every refusal code through the client, the status sequence, deferral, cancel, resume, rollback and the
// boot result in the next hello.
// Build and run: scripts/run-host-tests.sh   (argument: path of test/vectors/ota_vectors.json)
#include <stdio.h>
#include <string.h>

#include <functional>
#include <string>
#include <vector>

#include "FakeOtaPlatform.h"
#include "FakeTransport.h"
#include "edge/EdgeClient.h"
#include "edge/EdgeOta.h"

static int g_failed = 0, g_checks = 0;
static const char* g_test = "";

inline std::string toStr(const std::string& s) { return s; }
inline std::string toStr(const char* s) { return s ? s : "(null)"; }
inline std::string toStr(long long v) { return std::to_string(v); }
inline std::string toStr(int v) { return std::to_string(v); }
inline std::string toStr(unsigned v) { return std::to_string(v); }
inline std::string toStr(unsigned long v) { return std::to_string(v); }
inline std::string toStr(unsigned long long v) { return std::to_string(v); }
inline std::string toStr(bool v) { return v ? "true" : "false"; }
inline std::string toStr(const std::vector<std::string>& v) {
  std::string s = "[";
  for (size_t i = 0; i < v.size(); ++i) s += (i ? ", " : "") + v[i];
  return s + "]";
}
inline std::string toStr(const std::vector<uint32_t>& v) {
  std::string s = "[";
  for (size_t i = 0; i < v.size(); ++i) s += (i ? ", " : "") + std::to_string(v[i]);
  return s + "]";
}

#define CHECK(cond)                                                         \
  do {                                                                      \
    ++g_checks;                                                             \
    if (!(cond)) {                                                          \
      ++g_failed;                                                           \
      printf("  FAIL %s (%s:%d): %s\n", g_test, __FILE__, __LINE__, #cond); \
    }                                                                       \
  } while (0)
#define CHECK_EQ(a, b)                                                                                           \
  do {                                                                                                           \
    ++g_checks;                                                                                                  \
    auto _a = (a);                                                                                               \
    auto _b = (b);                                                                                               \
    if (!(_a == _b)) {                                                                                           \
      ++g_failed;                                                                                                \
      printf("  FAIL %s (%s:%d): %s == %s\n    got: %s\n    want: %s\n", g_test, __FILE__, __LINE__, #a, #b, \
             toStr(_a).c_str(), toStr(_b).c_str());                                                              \
    }                                                                                                            \
  } while (0)

struct Test {
  const char* name;
  std::function<void()> fn;
};
static std::vector<Test>& tests() {
  static std::vector<Test> t;
  return t;
}
struct Reg {
  Reg(const char* n, std::function<void()> f) { tests().push_back({n, f}); }
};
#define TEST(name)                     \
  static void name();                  \
  static Reg reg_##name(#name, &name); \
  static void name()

static JsonDocument parse(const std::string& s) {
  JsonDocument d;
  deserializeJson(d, s);
  return d;
}

// ---------------------------------------------------------------------------------------------------------------
// Vectors

static JsonDocument g_vectors;
static std::string g_keyA, g_keyB, g_keyIdA, g_keyIdB, g_image;

static bool loadVectors(const char* path) {
  FILE* f = fopen(path, "rb");
  if (!f) return false;
  std::string s;
  char buf[4096];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
  fclose(f);
  if (deserializeJson(g_vectors, s)) return false;
  g_keyA = g_vectors["keys"]["a"]["public_pem"].as<const char*>();
  g_keyB = g_vectors["keys"]["b"]["public_pem"].as<const char*>();
  g_keyIdA = g_vectors["keys"]["a"]["key_id"].as<const char*>();
  g_keyIdB = g_vectors["keys"]["b"]["key_id"].as<const char*>();
  g_image = g_vectors["image_ascii"].as<const char*>();
  return true;
}

static JsonObjectConst deviceCase(const char* name) {
  for (JsonObjectConst c : g_vectors["device"].as<JsonArrayConst>())
    if (!strcmp(c["name"].as<const char*>(), name)) return c;
  printf("  no device vector %s\n", name);
  return JsonObjectConst();
}

static const char* codeOrOk(const char* e) { return e ? e : "ok"; }

TEST(vector_key_ids) {
  EdgeOtaKey a, b;
  CHECK(edgeOtaParsePublicKey(g_keyA.c_str(), a));
  CHECK(edgeOtaParsePublicKey(g_keyB.c_str(), b));
  CHECK_EQ(a.id, g_keyIdA);
  CHECK_EQ(b.id, g_keyIdB);
  EdgeOtaKey bad;
  CHECK(!edgeOtaParsePublicKey("-----BEGIN PUBLIC KEY-----\nAAAA\n-----END PUBLIC KEY-----\n", bad));
  CHECK(!edgeOtaParsePublicKey("not a key", bad));
  CHECK(!edgeOtaParsePublicKey(g_vectors["keys"]["a"]["private_pem"].as<const char*>(), bad));
}

TEST(vectors_canonical) {
  for (JsonObjectConst c : g_vectors["canonical"].as<JsonArrayConst>()) {
    JsonObjectConst mo = c["manifest"];
    EdgeOtaManifest m;
    m.v = mo["v"];
    m.product = mo["product"].as<const char*>();
    m.target = mo["target"].as<const char*>();
    m.version = mo["version"].as<const char*>();
    m.securityVersion = mo["security_version"].as<int64_t>();
    m.size = mo["size"].as<int64_t>();
    m.sha256 = mo["sha256"].as<const char*>();
    m.keyId = mo["key_id"].as<const char*>();
    m.createdAt = mo["created_at"].as<const char*>();
    std::string want = c["canonical"].as<const char*>();
    CHECK_EQ(edgeOtaCanonical(m), want);
    EdgeOtaManifest back;
    CHECK_EQ(codeOrOk(edgeOtaParseManifest(want.data(), want.size(), back)), "ok");
    CHECK_EQ(edgeOtaCanonical(back), want);
  }
}

TEST(vectors_verify) {
  int n = 0;
  for (JsonObjectConst c : g_vectors["verify"].as<JsonArrayConst>()) {
    EdgeOtaKey key;
    CHECK(edgeOtaParsePublicKey(g_vectors["keys"][c["key"].as<const char*>()]["public_pem"].as<const char*>(), key));
    std::string manifest = c["manifest"].as<const char*>();
    const char* got = edgeOtaVerifyPlatform(key, manifest.data(), manifest.size(), c["sig"].as<const char*>());
    std::string label = std::string(c["name"].as<const char*>()) + ": ";
    CHECK_EQ(label + codeOrOk(got), label + c["expect"].as<const char*>());
    ++n;
  }
  CHECK_EQ(n, 11);
}

static EdgeOtaDeviceInfo deviceInfo(JsonObjectConst dv, std::vector<EdgeOtaKey>& keys) {
  keys.clear();
  for (JsonVariantConst id : dv["trusted_key_ids"].as<JsonArrayConst>()) {
    EdgeOtaKey k;
    edgeOtaParsePublicKey(id.as<std::string>() == g_keyIdA ? g_keyA.c_str() : g_keyB.c_str(), k);
    keys.push_back(k);
  }
  EdgeOtaDeviceInfo d;
  d.product = dv["product"].as<const char*>();
  d.target = dv["target"].as<const char*>();
  d.keys = keys.data();
  d.keyCount = keys.size();
  d.securityVersion = dv["security_version"].as<int64_t>();
  d.slotBytes = dv["slot_bytes"].as<uint32_t>();
  return d;
}

TEST(vectors_device) {
  int n = 0;
  for (JsonObjectConst c : g_vectors["device"].as<JsonArrayConst>()) {
    std::vector<EdgeOtaKey> keys;
    EdgeOtaDeviceInfo dev = deviceInfo(c["device"], keys);
    std::string manifest = c["manifest"].as<const char*>();
    EdgeOtaManifest m;
    const char* got = edgeOtaCheckOffer(dev, manifest.data(), manifest.size(), c["sig"].as<const char*>(), m);
    std::string label = std::string(c["name"].as<const char*>()) + ": ";
    CHECK_EQ(label + codeOrOk(got), label + c["expect"].as<const char*>());
    ++n;
  }
  CHECK_EQ(n, 11);
}

TEST(manifest_field_rules) {
  std::string good = deviceCase("accepted")["manifest"].as<const char*>();
  EdgeOtaManifest m;
  CHECK(!edgeOtaParseManifest(good.data(), good.size(), m));
  auto code = [](std::string s) {
    EdgeOtaManifest x;
    return std::string(codeOrOk(edgeOtaParseManifest(s.data(), s.size(), x)));
  };
  auto with = [&](const char* from, const char* to) {
    std::string s = good;
    size_t at = s.find(from);
    if (at != std::string::npos) s.replace(at, strlen(from), to);
    return s;
  };
  CHECK_EQ(code(with("\"size\":20", "\"size\":0")), "invalid_manifest");
  CHECK_EQ(code(with("\"size\":20", "\"size\":16777217")), "invalid_manifest");
  CHECK_EQ(code(with("\"size\":20", "\"size\":20.0")), "invalid_manifest");
  CHECK_EQ(code(with("\"size\":20", "\"size\":\"20\"")), "invalid_manifest");
  CHECK_EQ(code(with("\"security_version\":3", "\"security_version\":2147483648")), "invalid_manifest");
  CHECK_EQ(code(with("\"security_version\":3", "\"security_version\":-1")), "invalid_manifest");
  CHECK_EQ(code(with("2026-12-11T10:00:00Z", "2026-02-30T10:00:00Z")), "invalid_manifest");
  CHECK_EQ(code(with("2026-12-11T10:00:00Z", "2026-12-11T24:00:00Z")), "invalid_manifest");
  CHECK_EQ(code(with("2026-12-11T10:00:00Z", "2028-02-29T10:00:00Z")), "ok");  // a leap day is a valid time
  CHECK_EQ(code(with("2026-12-11T10:00:00Z", "2027-02-29T10:00:00Z")), "invalid_manifest");
  CHECK_EQ(code(with("\"target\":\"esp32\"", "\"target\":\"ESP32\"")), "invalid_manifest");
  CHECK_EQ(code(with("k_0b9343b0651d6ce5", "k_0B9343B0651D6CE5")), "invalid_manifest");
  CHECK_EQ(code(good + " "), "not_canonical");
  CHECK_EQ(code("[]"), "invalid_manifest");
  CHECK_EQ(code(""), "invalid_manifest");
  CHECK_EQ(code(std::string(1025, ' ')), "invalid_manifest");
}

TEST(base64_like_go) {
  std::string out;
  CHECK(edgeOtaBase64Decode("TWFu", 4, out) && out == "Man");
  CHECK(edgeOtaBase64Decode("TWE=", 4, out) && out == "Ma");
  CHECK(edgeOtaBase64Decode("TQ==", 4, out) && out == "M");
  CHECK(edgeOtaBase64Decode("TW\r\nFu", 6, out) && out == "Man");
  CHECK(!edgeOtaBase64Decode("TWE", 3, out));    // padding required
  CHECK(!edgeOtaBase64Decode("T===", 4, out));
  CHECK(!edgeOtaBase64Decode("TQ==TWFu", 8, out));  // data after padding
  CHECK(!edgeOtaBase64Decode("TW-u", 4, out));   // URL alphabet
  CHECK(!edgeOtaBase64Decode("TW u", 4, out));
}

// ---------------------------------------------------------------------------------------------------------------
// The client

struct OtaRig {
  FakeOtaPlatform& p;
  FakeTransport t;
  EdgeClient c{t};
  bool enabled = false;

  OtaRig(FakeOtaPlatform& platform, uint32_t securityVersion = 3, const char* fw = "1.3.0", bool begin = true)
      : p(platform) {
    c.device("relay1").event("tick");
    c.setFirmwareVersion(fw);
    enabled = c.enableOta("pump-ctl", g_keyA.c_str(), securityVersion, p);
    if (begin) c.begin("are_ep_test_secret", "router.test");
  }
  void connect() {
    c.loop();
    t.open();
    c.loop();  // hello
  }
  void welcome() {
    t.recv(R"({"v":2,"type":"welcome","epoch":1,"generation":1,"endpoint_id":"ep_test","accepted":{"relay1":[]},"pending":{}})");
    c.loop();
  }
  void up() {
    connect();
    welcome();
  }
  JsonDocument hello() {
    for (auto& f : t.sent) {
      JsonDocument d = parse(f);
      if (d["type"] == "hello") return d;
    }
    return JsonDocument();
  }
  void offer(JsonObjectConst vec, const char* id = "rt_1", uint32_t ttl = 600000, const char* url = nullptr) {
    JsonDocument d;
    d["v"] = 2;
    d["type"] = "ota";
    d["id"] = id;
    d["url"] = url ? std::string(url) : std::string("/v1/edge/firmware/") + id;
    d["manifest"] = vec["manifest"];
    d["sig"] = vec["sig"];
    d["ttl_ms"] = ttl;
    std::string s;
    serializeJson(d, s);
    t.recv(s);
  }
  // ota_status frames as "status", "downloading:<pct>", "failed:<error>", "deferred:<retry_after_s>".
  std::vector<std::string> statuses(const char* id = nullptr) {
    std::vector<std::string> out;
    for (auto& f : t.sent) {
      JsonDocument d = parse(f);
      if (d["type"] != "ota_status") continue;
      if (id && d["id"] != id) continue;
      std::string s = d["status"].as<const char*>();
      if (!d["pct"].isNull()) s += ":" + std::to_string(d["pct"].as<int>());
      if (!d["error"].isNull()) s += std::string(":") + d["error"].as<const char*>();
      if (!d["retry_after_s"].isNull()) s += ":" + std::to_string(d["retry_after_s"].as<int>());
      out.push_back(s);
    }
    return out;
  }
  void run(uint32_t ms, uint32_t step = 100) {
    for (uint32_t done = 0; done < ms; done += step) {
      t.now += step;
      c.loop();
    }
  }
};

static void useImage(FakeOtaPlatform& p) {
  p.image.assign(g_image.begin(), g_image.end());
  p.chunk = 2;  // 20 bytes: one decile per read
}

static std::vector<std::string> fullSequence() {
  return {"accepted", "downloading:0", "downloading:10", "downloading:20", "downloading:30", "downloading:40",
          "downloading:50", "downloading:60", "downloading:70", "downloading:80", "downloading:90",
          "downloading:100", "verifying", "installing", "rebooting"};
}

TEST(hello_announces_ota) {
  FakeOtaPlatform p;
  OtaRig r(p);
  CHECK(r.enabled);
  CHECK(r.c.addOtaKey(g_keyB.c_str()));
  CHECK(!r.c.addOtaKey(g_keyB.c_str()));  // at most two, no duplicates
  r.connect();
  JsonDocument h = r.hello();
  bool hasOta = false;
  for (JsonVariantConst f : h["device"]["features"].as<JsonArrayConst>()) hasOta |= f == "ota";
  CHECK(hasOta);
  JsonObjectConst o = h["device"]["ota"];
  CHECK_EQ(std::string(o["target"] | ""), std::string("esp32"));
  CHECK_EQ(std::string(o["product"] | ""), std::string("pump-ctl"));
  CHECK_EQ(o["key_ids"].size(), (size_t)2);
  CHECK_EQ(std::string(o["key_ids"][0] | ""), g_keyIdA);
  CHECK_EQ(std::string(o["key_ids"][1] | ""), g_keyIdB);
  CHECK_EQ(o["security_version"].as<int>(), 3);
  CHECK_EQ(o["slot_bytes"].as<unsigned long>(), 1310720ul);
  CHECK(h["ota"].isNull());  // no update result to report
}

TEST(not_announced_without_valid_setup) {
  FakeOtaPlatform p;
  FakeTransport t;
  EdgeClient c{t};
  c.device("relay1").event("tick");
  CHECK(!c.enableOta("pump-ctl", "-----BEGIN PUBLIC KEY-----\nAAAA\n-----END PUBLIC KEY-----\n", 1, p));
  CHECK(!c.enableOta("Pump Ctl", g_keyA.c_str(), 1, p));
  p.slot = 0;
  CHECK(!c.enableOta("pump-ctl", g_keyA.c_str(), 1, p));
  CHECK(c.ota() == nullptr);
  c.begin("are_ep_test_secret", "router.test");
  c.loop();
  t.open();
  c.loop();
  JsonDocument h = parse(t.sent.at(0));
  for (JsonVariantConst f : h["device"]["features"].as<JsonArrayConst>()) CHECK(f != "ota");
  CHECK(h["device"]["ota"].isNull());
  // An ota frame to a client without OTA is ignored like any unknown type.
  t.recv(R"({"v":2,"type":"ota","id":"rt_x","url":"/v1/edge/firmware/rt_x","manifest":"{}","sig":"AA==","ttl_ms":1000})");
  c.loop();
  CHECK_EQ(t.sent.size(), (size_t)1);
}

// Every device vector through the client: the first ota_status is accepted, or failed with the vector's code.
TEST(device_vectors_through_the_client) {
  for (JsonObjectConst c : g_vectors["device"].as<JsonArrayConst>()) {
    JsonObjectConst dv = c["device"];
    FakeOtaPlatform p;
    p.targetName = dv["target"].as<const char*>();
    p.slot = dv["slot_bytes"];
    useImage(p);
    FakeTransport t;
    EdgeClient cl{t};
    cl.device("relay1").event("tick");
    JsonArrayConst ids = dv["trusted_key_ids"];
    const char* first = ids[0].as<std::string>() == g_keyIdA ? g_keyA.c_str() : g_keyB.c_str();
    CHECK(cl.enableOta(dv["product"], first, dv["security_version"].as<uint32_t>(), p));
    if (ids.size() > 1) CHECK(cl.addOtaKey(ids[1].as<std::string>() == g_keyIdA ? g_keyA.c_str() : g_keyB.c_str()));
    cl.begin("are_ep_test_secret", "router.test");
    cl.loop();
    t.open();
    cl.loop();
    t.recv(R"({"v":2,"type":"welcome","epoch":1,"generation":1,"endpoint_id":"ep_test","accepted":{"relay1":[]},"pending":{}})");
    cl.loop();
    JsonDocument d;
    d["v"] = 2;
    d["type"] = "ota";
    d["id"] = "rt_v";
    d["url"] = "/v1/edge/firmware/rt_v";
    d["manifest"] = c["manifest"];
    d["sig"] = c["sig"];
    d["ttl_ms"] = 600000;
    std::string s;
    serializeJson(d, s);
    t.recv(s);
    cl.loop();
    std::string want = std::string(c["expect"].as<const char*>()) == "ok" ? "accepted"
                                                                       : std::string("failed:") + c["expect"].as<const char*>();
    std::string got = "(none)";
    for (auto& f : t.sent) {
      JsonDocument x = parse(f);
      if (x["type"] != "ota_status") continue;
      got = x["status"].as<std::string>();
      if (!x["error"].isNull()) got += ":" + x["error"].as<std::string>();
      break;
    }
    std::string label = std::string(c["name"].as<const char*>()) + ": ";
    CHECK_EQ(label + got, label + want);
  }
}

TEST(update_status_sequence_and_reboot) {
  FakeOtaPlatform p;
  useImage(p);
  OtaRig r(p);
  r.up();
  r.offer(deviceCase("accepted"));
  r.c.loop();
  CHECK_EQ(r.statuses(), fullSequence());
  CHECK_EQ(p.openPaths.at(0), std::string("/v1/edge/firmware/rt_1"));
  CHECK_EQ(p.openAuth.at(0), std::string("Bearer are_ep_test_secret"));
  CHECK(std::string(p.written.begin(), p.written.end()) == g_image);
  CHECK_EQ(p.boot, std::string("app1"));
  CHECK_EQ(p.restarts, 0);
  r.run(1500);
  CHECK_EQ(p.restarts, 1);  // restarted after the rebooting frame had time to leave
  CHECK(p.store.count("pending") == 1);

  // Boot into the new image: hello reports it, the first welcome confirms it.
  p.reboot();
  p.pending = true;  // the bootloader keeps it pending until confirmed
  OtaRig n(p, 3, "1.4.0");
  CHECK(n.c.ota()->confirming());
  n.connect();
  JsonDocument h = n.hello();
  CHECK_EQ(std::string(h["ota"]["id"] | ""), std::string("rt_1"));
  CHECK_EQ(std::string(h["ota"]["result"] | ""), std::string("booted"));
  CHECK_EQ(std::string(h["fw"] | ""), std::string("1.4.0"));
  n.welcome();
  CHECK_EQ(n.statuses(), std::vector<std::string>{"confirmed"});
  CHECK_EQ(p.markValidCalls, 1);
  CHECK(!p.pending);
  CHECK(p.store.count("pending") == 0);
  CHECK(!n.c.ota()->confirming());
  // The next hello carries no result.
  n.t.drop();
  n.run(3000);
  n.t.sent.clear();
  n.t.open();
  n.c.loop();
  CHECK(n.hello()["ota"].isNull());
}

TEST(deferral) {
  FakeOtaPlatform p;
  useImage(p);
  OtaRig r(p);
  int asked = 0;
  std::string seenVersion;
  r.c.onOta([&](const EdgeOtaOffer& o) {
    ++asked;
    seenVersion = o.version;
    return false;
  });
  r.up();
  r.offer(deviceCase("accepted"));
  r.c.loop();
  CHECK_EQ(asked, 1);
  CHECK_EQ(seenVersion, std::string("1.4.0"));
  CHECK_EQ(r.statuses(), std::vector<std::string>{"deferred:900"});
  CHECK(p.opens.empty());
  // A custom retry delay, then accepting the next offer.
  r.c.onOta([&](const EdgeOtaOffer&) { return ++asked > 2; }, 60);
  r.t.sent.clear();
  r.offer(deviceCase("accepted"));
  r.c.loop();
  CHECK_EQ(r.statuses(), std::vector<std::string>{"deferred:60"});
  r.t.sent.clear();
  r.offer(deviceCase("accepted"));
  r.c.loop();
  CHECK_EQ(r.statuses(), fullSequence());
}

TEST(refused_offer_is_never_shown_to_the_sketch) {
  FakeOtaPlatform p;
  useImage(p);
  OtaRig r(p);
  int asked = 0;
  r.c.onOta([&](const EdgeOtaOffer&) { return ++asked, true; });
  r.up();
  r.offer(deviceCase("signature wrong"));
  r.c.loop();
  CHECK_EQ(asked, 0);
  CHECK_EQ(r.statuses(), std::vector<std::string>{"failed:bad_signature"});
  CHECK(p.opens.empty());
}

TEST(cancel_during_download) {
  FakeOtaPlatform p;
  useImage(p);
  p.stallAt = 10;
  OtaRig r(p);
  r.up();
  r.offer(deviceCase("accepted"));
  r.c.loop();
  CHECK_EQ(std::string(r.c.ota()->phase()), std::string("downloading"));
  r.t.recv(R"({"v":2,"type":"ota_cancel","id":"rt_other"})");  // another id: ignored
  r.c.loop();
  CHECK_EQ(std::string(r.c.ota()->phase()), std::string("downloading"));
  r.t.recv(R"({"v":2,"type":"ota_cancel","id":"rt_1"})");
  r.c.loop();
  std::vector<std::string> st = r.statuses();
  CHECK_EQ(st.back(), std::string("failed:cancelled"));
  CHECK_EQ(std::string(r.c.ota()->phase()), std::string("idle"));
  CHECK_EQ(p.aborts, 1);
  CHECK_EQ(p.boot, std::string("app0"));
}

TEST(repeated_offer_during_download_reports_progress) {
  FakeOtaPlatform p;
  useImage(p);
  p.stallAt = 10;
  OtaRig r(p);
  r.up();
  r.offer(deviceCase("accepted"));
  r.c.loop();
  r.t.sent.clear();
  r.offer(deviceCase("accepted"));  // offered again (reconnect): say where it stands
  r.c.loop();
  CHECK_EQ(r.statuses(), std::vector<std::string>{"downloading:50"});
  r.t.sent.clear();
  r.offer(deviceCase("accepted"), "rt_2");  // another update while busy: ignored
  r.c.loop();
  CHECK(r.statuses().empty());
  p.stallAt = -1;
  r.c.loop();
  CHECK_EQ(r.statuses().back(), std::string("rebooting"));
}

TEST(resume_after_a_drop_with_range) {
  FakeOtaPlatform p;
  useImage(p);
  p.dropAt = 8;
  OtaRig r(p);
  r.up();
  r.offer(deviceCase("accepted"));
  r.c.loop();
  CHECK_EQ(std::string(r.c.ota()->phase()), std::string("retry"));
  CHECK_EQ(r.c.ota()->received(), 8u);
  r.run(1000);
  CHECK_EQ(p.opens, (std::vector<uint32_t>{0, 8}));
  CHECK(std::string(p.written.begin(), p.written.end()) == g_image);
  CHECK_EQ(r.statuses(), fullSequence());
}

TEST(server_ignoring_range_restarts_the_image) {
  FakeOtaPlatform p;
  useImage(p);
  p.dropAt = 8;
  p.ignoreRange = true;
  OtaRig r(p);
  r.up();
  r.offer(deviceCase("accepted"));
  r.c.loop();
  r.run(1000);
  CHECK_EQ(p.opens, (std::vector<uint32_t>{0, 8}));
  CHECK(std::string(p.written.begin(), p.written.end()) == g_image);
  CHECK_EQ(r.statuses().back(), std::string("rebooting"));
}

TEST(download_failures) {
  {  // 403 no_live_offer
    FakeOtaPlatform p;
    useImage(p);
    p.answerStatus = 403;
    OtaRig r(p);
    r.up();
    r.offer(deviceCase("accepted"));
    r.c.loop();
    CHECK_EQ(r.statuses(), (std::vector<std::string>{"accepted", "failed:download_failed"}));
    CHECK_EQ(p.aborts, 1);
  }
  {  // no answer: 5 retries with backoff, then download_failed
    FakeOtaPlatform p;
    useImage(p);
    p.noAnswer = true;
    OtaRig r(p);
    r.up();
    r.offer(deviceCase("accepted"));
    r.c.loop();
    r.run(70000, 500);
    CHECK_EQ(p.opens.size(), (size_t)6);
    CHECK_EQ(r.statuses(), (std::vector<std::string>{"accepted", "failed:download_failed"}));
  }
  {  // a url outside the firmware route
    FakeOtaPlatform p;
    useImage(p);
    OtaRig r(p);
    r.up();
    r.offer(deviceCase("accepted"), "rt_1", 600000, "https://evil.example/fw.bin");
    r.c.loop();
    CHECK_EQ(r.statuses(), std::vector<std::string>{"failed:download_failed"});
    CHECK(p.opens.empty());
  }
}

TEST(hash_mismatch) {
  {
    FakeOtaPlatform p;
    useImage(p);
    p.image[3] ^= 1;  // same size, other bytes
    OtaRig r(p);
    r.up();
    r.offer(deviceCase("accepted"));
    r.c.loop();
    std::vector<std::string> st = r.statuses();
    CHECK_EQ(st.at(st.size() - 2), std::string("verifying"));
    CHECK_EQ(st.back(), std::string("failed:hash_mismatch"));
    CHECK_EQ(p.boot, std::string("app0"));  // never activated
    CHECK(p.store.count("pending") == 0);
  }
  {  // the router's X-Firmware-SHA256 already disagrees: nothing is written
    FakeOtaPlatform p;
    useImage(p);
    p.shaHeader = std::string(64, 'a');
    OtaRig r(p);
    r.up();
    r.offer(deviceCase("accepted"));
    r.c.loop();
    CHECK_EQ(r.statuses(), (std::vector<std::string>{"accepted", "failed:hash_mismatch"}));
    CHECK(p.written.empty());
  }
}

TEST(low_memory_and_write_failures) {
  {
    FakeOtaPlatform p;
    useImage(p);
    p.heap = 50000;
    OtaRig r(p);
    r.up();
    r.offer(deviceCase("accepted"));
    r.c.loop();
    CHECK_EQ(r.statuses(), std::vector<std::string>{"failed:low_memory"});
  }
  auto run = [](std::function<void(FakeOtaPlatform&)> setup) {
    FakeOtaPlatform p;
    useImage(p);
    setup(p);
    OtaRig r(p);
    r.up();
    r.offer(deviceCase("accepted"));
    r.c.loop();
    std::vector<std::string> st = r.statuses();
    CHECK_EQ(st.back(), std::string("failed:write_failed"));
    CHECK_EQ(p.boot, std::string("app0"));
    CHECK(p.store.count("pending") == 0);
  };
  run([](FakeOtaPlatform& p) { p.failBegin = true; });
  run([](FakeOtaPlatform& p) { p.failWrite = true; });
  run([](FakeOtaPlatform& p) { p.failEnd = true; });
  run([](FakeOtaPlatform& p) { p.failActivate = true; });
  run([](FakeOtaPlatform& p) { p.failSave = true; });
}

// Install the accepted vector and restart into it.
static void install(FakeOtaPlatform& p, const char* vector = "accepted") {
  useImage(p);
  OtaRig r(p);
  r.up();
  r.offer(deviceCase(vector));
  r.c.loop();
  r.run(1500);
  CHECK_EQ(p.restarts, 1);
  p.reboot();
}

TEST(rollback_after_three_boots_without_a_welcome) {
  FakeOtaPlatform p;
  install(p);
  for (int boot = 1; boot <= 3; ++boot) {
    OtaRig n(p, 3, "1.4.0");
    CHECK(n.c.ota()->confirming());
    CHECK_EQ(p.rollbacks, 0);
    n.c.loop();  // crashes before a welcome
    p.reboot();
  }
  OtaRig n(p, 3, "1.4.0");  // fourth boot of the new image
  CHECK_EQ(p.rollbacks, 1);
  CHECK_EQ(p.rolledBackTo, std::string("app0"));
  p.reboot();
  CHECK_EQ(p.running, std::string("app0"));
  // The old image reports the result in hello and after the welcome.
  OtaRig old(p, 3, "1.3.0");
  CHECK(!old.c.ota()->confirming());
  old.connect();
  JsonDocument h = old.hello();
  CHECK_EQ(std::string(h["ota"]["id"] | ""), std::string("rt_1"));
  CHECK_EQ(std::string(h["ota"]["result"] | ""), std::string("rolled_back"));
  old.welcome();
  CHECK_EQ(old.statuses(), std::vector<std::string>{"rolled_back"});
  CHECK(p.store.count("pending") == 0);
  CHECK_EQ(old.c.ota()->securityVersion(), 3);
}

TEST(rollback_after_ten_minutes_without_a_welcome) {
  FakeOtaPlatform p;
  install(p);
  OtaRig n(p, 3, "1.4.0");
  n.c.loop();
  n.t.refuse(503);  // the new image cannot reach the platform
  n.run(599000, 1000);
  CHECK_EQ(p.rollbacks, 0);
  n.run(2000, 1000);
  CHECK_EQ(p.rollbacks, 1);
  CHECK_EQ(p.rolledBackTo, std::string("app0"));
}

TEST(bootloader_rollback_is_reported) {
  FakeOtaPlatform p;
  install(p);
  p.boot = p.running = "app0";  // the bootloader went back after a reset of the unconfirmed image
  OtaRig old(p, 3, "1.3.0");
  old.connect();
  CHECK_EQ(std::string(old.hello()["ota"]["result"] | ""), std::string("rolled_back"));
  old.welcome();
  CHECK_EQ(old.statuses(), std::vector<std::string>{"rolled_back"});
}

TEST(downgrade_refused_after_a_security_version_update) {
  FakeOtaPlatform p;
  install(p, "security version higher than stored");  // security_version 4
  {
    OtaRig n(p, 4, "1.4.0");
    n.up();
    CHECK_EQ(n.statuses(), std::vector<std::string>{"confirmed"});
    CHECK_EQ(n.c.ota()->securityVersion(), 4);
    CHECK_EQ(p.store["sv"], std::string("4"));
  }
  // Even an image that compiles in 3 reports and enforces the stored 4.
  OtaRig n(p, 3, "1.4.0");
  n.up();
  CHECK_EQ(n.hello()["device"]["ota"]["security_version"].as<int>(), 4);
  n.offer(deviceCase("accepted"));  // security_version 3
  n.c.loop();
  CHECK_EQ(n.statuses(), std::vector<std::string>{"failed:security_version_too_low"});
}

TEST(status_while_disconnected_is_sent_after_the_next_welcome) {
  FakeOtaPlatform p;
  useImage(p);
  p.stallAt = 10;
  OtaRig r(p);
  r.up();
  r.offer(deviceCase("accepted"));
  r.c.loop();
  r.t.drop();  // the socket drops; the download goes on
  p.stallAt = -1;
  r.c.loop();
  CHECK_EQ(std::string(r.c.ota()->phase()), std::string("rebooting"));
  r.t.sent.clear();
  r.run(1000);  // reconnect attempt
  r.t.open();
  r.c.loop();
  r.welcome();
  CHECK_EQ(r.statuses(), std::vector<std::string>{"rebooting"});
}

TEST(expired_offer_is_dropped) {
  FakeOtaPlatform p;
  useImage(p);
  OtaRig r(p);
  r.connect();  // hello sent, no welcome yet
  r.offer(deviceCase("accepted"), "rt_1", 1000);
  r.t.now += 2000;
  r.welcome();
  r.c.loop();
  CHECK(r.statuses().empty());
  CHECK(p.opens.empty());
}

int main(int argc, char** argv) {
  const char* path = argc > 1 ? argv[1] : "test/vectors/ota_vectors.json";
  if (!loadVectors(path)) {
    printf("cannot read the OTA vectors at %s\n", path);
    return 2;
  }
  for (auto& t : tests()) {
    g_test = t.name;
    int before = g_failed;
    t.fn();
    printf("%s %s\n", g_failed == before ? "PASS" : "FAIL", t.name);
  }
  printf("\n%zu tests, %d checks, %d failed\n", tests().size(), g_checks, g_failed);
  return g_failed ? 1 : 0;
}

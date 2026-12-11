// Plain-HTTP EdgeHttpClient for the desktop: the demo client and the tests run it against the conformance server
// (no TLS). A file-backed EdgeKeyStore keeps the provisioned key across runs, like NVS across boots.
#pragma once

#include <string>

#include "edge/EdgeHttpClient.h"
#include "edge/EdgeKeyStore.h"

class HostHttpClient : public EdgeHttpClient {
 public:
  HostHttpClient();
  bool postJson(const char* host, uint16_t port, const char* path, const char* authorization, const char* body,
                int& status, std::string& response) override;
};

// One file per slot: <path> (Current) and <path>.next (Next). Written to a temp file, then renamed.
class HostFileKeyStore : public EdgeKeyStore {
 public:
  explicit HostFileKeyStore(const std::string& path) : _path(path) {}
  bool load(Slot slot, std::string& key) override;
  bool save(Slot slot, const char* key) override;
  bool erase(Slot slot) override;

 private:
  std::string file(Slot slot) const { return slot == Next ? _path + ".next" : _path; }
  std::string _path;
};

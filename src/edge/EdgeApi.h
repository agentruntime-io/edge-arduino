// AgentRuntime Edge - the part of the sketch API that does not depend on the build.
// SPDX-License-Identifier: MIT
//
// A sketch picks its build with one line, #include <AgentRuntimeEdge.h> (full) or #include <AgentRuntimeEdgeLite.h>
// (Lite), and uses the same names and signatures with both. The classes whose layout differs between the builds live
// in an inline namespace per build (EDGE_API_NS), so a program that links code of both never mixes them up.
#pragma once

#include <stddef.h>
#include <stdint.h>

#if defined(EDGE_API_FULL) && defined(EDGE_API_LITE)
#error "Include AgentRuntimeEdge.h (full build) or AgentRuntimeEdgeLite.h (Lite build), not both."
#elif defined(EDGE_API_FULL)
#define EDGE_API_NS edge_full
#elif defined(EDGE_API_LITE)
#define EDGE_API_NS edge_lite
#else
#error "Include AgentRuntimeEdge.h (full build) or AgentRuntimeEdgeLite.h (Lite build) instead of this file."
#endif

// The connection, as told to onStatus(status, detail). Lite never reports the ones for provisioning and key rotation.
enum class EdgeStatus : uint8_t {
  Connecting,           // a connection attempt started
  Connected,            // socket open, hello sent, waiting for welcome
  Ready,                // welcome received; commands, events and state flow
  Disconnected,         // the connection dropped; a reconnect is scheduled (detail: the close reason, if any)
  Unauthorized,         // the server refused the key (HTTP 401); retried with backoff
  Unavailable,          // the server could not check the key (HTTP 503); retried with backoff
  Revoked,              // close "revoked": stopped until setKey() changes the key
  InvalidCapabilities,  // the declarations are wrong (detail says what); stopped
  ServerError,          // the server sent an error frame (detail: its code)
  ProfileRefused,       // the platform refused the profile (detail: the code); tried again after 150-300 s
  Asleep,               // sleep() was sent and the connection closed
  Provisioning,         // asking for this board's own key with the provisioning key (beginProvisioned)
  Provisioned,          // got the key and stored it (detail: endpoint id); connecting next
  ProvisioningRefused,  // the provisioning key was refused (detail: code, for example already_provisioned); retried slowly
  EnrollmentPending,    // waiting until an admin approves the board (HTTP 403 enrollment_pending); retried with backoff
  KeyRotated,           // the platform rotated the endpoint key: the new key is stored and in use (no key in detail)
};

inline const char* edgeStatusName(EdgeStatus s) {
  switch (s) {
    case EdgeStatus::Connecting: return "connecting";
    case EdgeStatus::Connected: return "connected";
    case EdgeStatus::Ready: return "ready";
    case EdgeStatus::Disconnected: return "disconnected";
    case EdgeStatus::Unauthorized: return "unauthorized";
    case EdgeStatus::Unavailable: return "unavailable";
    case EdgeStatus::Revoked: return "revoked";
    case EdgeStatus::InvalidCapabilities: return "invalid_capabilities";
    case EdgeStatus::ServerError: return "server_error";
    case EdgeStatus::ProfileRefused: return "profile_refused";
    case EdgeStatus::Asleep: return "asleep";
    case EdgeStatus::Provisioning: return "provisioning";
    case EdgeStatus::Provisioned: return "provisioned";
    case EdgeStatus::ProvisioningRefused: return "provisioning_refused";
    case EdgeStatus::EnrollmentPending: return "enrollment_pending";
    case EdgeStatus::KeyRotated: return "key_rotated";
  }
  return "?";
}

// What emit() did with the event. ok(): it is kept until the platform acknowledges it.
struct EdgeEmit {
  enum Outcome : uint8_t {
    Persisted,         // committed to flash; survives power loss (full build)
    BufferedVolatile,  // in the RAM outbox
    RejectedCapacity,  // the outbox is full
    RejectedBudget,    // flash write budget spent; persistent event without fallbackRam (full build)
    RejectedSize,      // the values are larger than the largest record that can be kept
    StorageFailed,     // the flash write failed; persistent event without fallbackRam (full build)
    RejectedRate,      // over the live event rate while connected and the RAM outbox is full (full build)
    NotAccepted,       // unknown event, a value that does not fit its field, or a resource the platform did not accept
  };
  Outcome outcome;
  EdgeEmit(Outcome o = NotAccepted) : outcome(o) {}
  bool ok() const { return outcome == Persisted || outcome == BufferedVolatile; }
  const char* name() const {
    switch (outcome) {
      case Persisted: return "persisted";
      case BufferedVolatile: return "buffered_volatile";
      case RejectedCapacity: return "rejected_capacity";
      case RejectedBudget: return "rejected_budget";
      case RejectedSize: return "rejected_size";
      case StorageFailed: return "storage_failed";
      case RejectedRate: return "rejected_rate";
      case NotAccepted: return "not_accepted";
    }
    return "?";
  }
  bool operator==(Outcome o) const { return outcome == o; }
  bool operator!=(Outcome o) const { return outcome != o; }
};

// What emit() does when the event's outbox space is full.
enum class EdgeOverflow : uint8_t { DropOldest, DropNewest };
// State history of a resource: off sends only the latest state; ram or persistent send every changed report() as an
// acknowledged history record.
enum class EdgeStateHistory : uint8_t { Off, Ram, Persistent };

// An interrupted journal entry found at boot (full build): the board restarted after it recorded that the command
// starts and before it recorded the outcome (power cut, crash, watchdog).
struct EdgeInterrupted {
  const char* id;
  const char* resource;
  const char* command;
  long long seq;
};
// What an onInterrupted() handler found out about it.
enum class EdgeVerdict : uint8_t { Unknown, Done, Failed };

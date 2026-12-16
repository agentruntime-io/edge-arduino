// AgentRuntime Edge Lite - what only the full build has.
// SPDX-License-Identifier: MIT
//
// The Lite build knows the names of the full build's features, so a sketch that uses one of them does not compile and
// the compiler says which header to include instead. Nothing is ignored silently. This file adds no code or data.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace edgecodec {
template <class...>
struct NeedsFull {
  static const bool ok = false;
};
}  // namespace edgecodec

struct EdgeOtaOffer;  // the full build's, named in onOta handlers

#define EDGE_NEEDS_FULL(what) \
  what " is not in the Lite build. Include <AgentRuntimeEdge.h> instead of <AgentRuntimeEdgeLite.h>."

// A member function of the full build: calling it stops the compiler with the message.
#define EDGE_FULL_ONLY(name, what)                                                 \
  template <class... A>                                                            \
  void name(A&&...) {                                                              \
    static_assert(edgecodec::NeedsFull<A...>::ok, EDGE_NEEDS_FULL(what));          \
  }

// An option of the full build: setting it stops the compiler with the message.
#define EDGE_FULL_ONLY_OPTION(type, what)                                          \
  struct type {                                                                    \
    type() {}                                                                      \
    type(const type&) {}                                                           \
    template <class T>                                                             \
    type(const T&) {                                                               \
      static_assert(edgecodec::NeedsFull<T>::ok, EDGE_NEEDS_FULL(what));           \
    }                                                                              \
    template <class T>                                                             \
    type& operator=(const T&) {                                                    \
      static_assert(edgecodec::NeedsFull<T>::ok, EDGE_NEEDS_FULL(what));           \
      return *this;                                                                \
    }                                                                              \
  };

namespace edgecodec {
EDGE_FULL_ONLY_OPTION(FullTracking, "The persistent command journal (tracking)")
EDGE_FULL_ONLY_OPTION(FullFallback, "The persistent event outbox (fallbackRam)")
EDGE_FULL_ONLY_OPTION(FullOverflow, "The event option overflow")
EDGE_FULL_ONLY_OPTION(FullMaxAge, "The event option maxAgeS")
struct PersistentTag {};
}  // namespace edgecodec

inline namespace EDGE_API_NS {

// How a command may be delivered; every field is optional (the platform picks by the action class). tracking needs
// the full build.
struct EdgeCommandOptions {
  const char* delivery = nullptr;  // "online_only", "queue_until_expiry", "desired_state" or "confirmed"
  int32_t maxQueueS = -1;          // 0-86400; -1: the preset's default. Must be 0 or -1 with online_only.
  edgecodec::FullTracking tracking;
  const char* retry = nullptr;     // "never": the platform never sends it again on its own
  uint32_t maxTriggerAgeS = 0;     // 1-86400: refused when the run's trigger event is older; 0: no limit
};

// Events of the Lite build are kept in RAM, the oldest dropped first. Persistent events need the full build.
struct EdgeDurability {
  enum Value : uint8_t { Ram };
  static constexpr edgecodec::PersistentTag Persistent{};
  EdgeDurability(Value) {}
  template <class T>
  EdgeDurability(const T&) {
    static_assert(edgecodec::NeedsFull<T>::ok, EDGE_NEEDS_FULL("The persistent event outbox (EdgeDurability::Persistent)"));
  }
  EdgeDurability(const EdgeDurability&) = default;
  EdgeDurability& operator=(const EdgeDurability&) = default;
};
struct EdgeEventOptions {
  EdgeDurability durability = EdgeDurability::Ram;
  edgecodec::FullFallback fallbackRam;
  edgecodec::FullOverflow overflow;
  edgecodec::FullMaxAge maxAgeS;
};

}  // inline namespace EDGE_API_NS

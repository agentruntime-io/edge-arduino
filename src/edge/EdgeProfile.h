// AgentRuntime Edge - device profiles (compact protocol spec section 2), used by both builds.
// SPDX-License-Identifier: MIT
//
// A profile is published in the cloud; its generated header (Console "Download Arduino header", or
// `agentruntime edge profile code <slug>@<version> --lang arduino`) defines kProfile: the profile's number, version
// and wire hash, plus a constant table of its resources, commands, events and typed fields. Both builds read the
// table to find handlers by number and to check typed values: Lite also numbers and encodes its frames with it, the
// full build uses it to turn field numbers and enum indices into the names JSON carries. Everything here is constant
// data in flash.
#pragma once

#include <stddef.h>
#include <stdint.h>

// Field types of a profile (spec 2.3).
enum EdgeFieldType : uint8_t {
  EdgeT_Bool = 1,
  EdgeT_I8,
  EdgeT_I16,
  EdgeT_I32,
  EdgeT_I64,
  EdgeT_U8,
  EdgeT_U16,
  EdgeT_U32,
  EdgeT_U64,
  EdgeT_F32,
  EdgeT_F64,
  EdgeT_Str,
  EdgeT_Bytes,
  EdgeT_Enum,
  EdgeT_Int,    // int without a width (CBOR only)
  EdgeT_Uint,   // uint without a width (CBOR only)
  EdgeT_Float,  // float without a width (CBOR only)
  EdgeT_Array,
  EdgeT_Object,
  EdgeT_Any,
};

static const uint8_t kEdgeFieldRequired = 1;

// One typed field: its number, type, flags (kEdgeFieldRequired), the largest string or bytes length (an enum or an
// array of enums: how many values the enum has, 0 in headers generated before 0.5.0), and its name.
struct EdgeFieldSpec {
  uint8_t n;
  uint8_t type;
  uint8_t flags;
  uint8_t maxLen;
  const char* name;
};

// A value (args, result, payload, state): its fields in ascending number and its encoding.
struct EdgeValueSpec {
  const EdgeFieldSpec* fields;
  uint8_t count;
  uint8_t fixed;  // 1: fixed positional encoding, 0: CBOR map keyed by field number
};

struct EdgeCommandSpec {
  uint8_t id;
  const char* name;
  EdgeValueSpec args;
  EdgeValueSpec result;
};

struct EdgeEventSpec {
  uint8_t id;
  const char* name;
  EdgeValueSpec fields;
};

struct EdgeResourceSpec {
  uint8_t index;
  const char* key;
  const EdgeCommandSpec* commands;
  uint8_t commandCount;
  const EdgeEventSpec* events;
  uint8_t eventCount;
  EdgeValueSpec state;
};

// More about one enum, object or array field: the enum's value names in index order, the object's fields, or the type
// of the array's items. Generated headers list one per such field (and per such array item) when EDGE_PROFILE_DETAILS is
// defined: the full build needs the names for JSON. Lite sends numbers, never reads the list, and leaves it out of the
// firmware (when the sketch includes the library before the profile header). A profile without such fields has no list.
#if !defined(EDGE_API_LITE)
#define EDGE_PROFILE_DETAILS 1
#endif
struct EdgeFieldDetail {
  const EdgeFieldSpec* field;
  const char* const* values;  // enum
  uint8_t valueCount;
  EdgeValueSpec fields;       // object
  const EdgeFieldSpec* item;  // array
};

// The profile a firmware was built against. number, version and hash go in hello; resources is the table.
struct EdgeProfileRef {
  uint32_t number;
  uint16_t version;
  uint8_t hash[8];
  const EdgeResourceSpec* resources = nullptr;
  uint8_t resourceCount = 0;
  const EdgeFieldDetail* details = nullptr;
  uint16_t detailCount = 0;
};

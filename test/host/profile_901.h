// The conformance server's test profile 901 (conformance/profile_901.json): the base test device (relay1) and the
// resource "types" of the codec checks, as a profile table in the shape of a generated header. The hash is the
// one the server pins (the first 8 bytes of SHA-256 of the table file with LF line endings, PORTING.md section 4).
// Used by the host conformance client on both builds.
#pragma once

#include <stdint.h>

#include <edge/EdgeProfile.h>

namespace Conformance901 {

namespace detail {
static const EdgeFieldSpec kR0C1Args[] = {{1, EdgeT_Bool, kEdgeFieldRequired, 0, "on"}};
static const EdgeFieldSpec kR0C1Result[] = {{1, EdgeT_Bool, 0, 0, "relay"}};
static const EdgeFieldSpec kR0E1Fields[] = {{1, EdgeT_U32, 0, 0, "count"}};
static const EdgeCommandSpec kR0Commands[] = {{1, "set_relay", {kR0C1Args, 1, 1}, {kR0C1Result, 1, 1}}};
static const EdgeEventSpec kR0Events[] = {{1, "button_pressed", {kR0E1Fields, 1, 1}}};
static const EdgeFieldSpec kR0State[] = {{1, EdgeT_Bool, 0, 0, "relay"}};

// types/echo: args and result are the same 20 fields (CBOR).
static const EdgeFieldSpec kR1C1Fields[] = {
    {1, EdgeT_Bool, kEdgeFieldRequired, 0, "b"},
    {2, EdgeT_Int, 0, 0, "i"},
    {3, EdgeT_I8, 0, 0, "i8"},
    {4, EdgeT_I16, 0, 0, "i16"},
    {5, EdgeT_I32, 0, 0, "i32"},
    {6, EdgeT_I64, 0, 0, "i64"},
    {7, EdgeT_Uint, 0, 0, "u"},
    {8, EdgeT_U8, 0, 0, "u8"},
    {9, EdgeT_U16, 0, 0, "u16"},
    {10, EdgeT_U32, 0, 0, "u32"},
    {11, EdgeT_U64, 0, 0, "u64"},
    {12, EdgeT_Float, 0, 0, "f"},
    {13, EdgeT_F32, 0, 0, "f32"},
    {14, EdgeT_F64, 0, 0, "f64"},
    {15, EdgeT_Str, 0, 64, "s"},
    {16, EdgeT_Bytes, 0, 32, "by"},
    {17, EdgeT_Enum, 0, 3, "e"},
    {18, EdgeT_Array, 0, 0, "arr"},
    {19, EdgeT_Object, 0, 0, "obj"},
    {20, EdgeT_Any, 0, 0, "any"},
};
static const EdgeFieldSpec kR1C2Result[] = {{1, EdgeT_U8, 0, 0, "n"}};
static const EdgeFieldSpec kR1C3Args[] = {{1, EdgeT_U32, kEdgeFieldRequired, 0, "bytes"}};
static const EdgeFieldSpec kR1C3Result[] = {{1, EdgeT_Str, 0, 0, "data"}};  // max_len 65535: over a u8, 0 = unbounded
static const EdgeCommandSpec kR1Commands[] = {
    {1, "echo", {kR1C1Fields, 20, 0}, {kR1C1Fields, 20, 0}},
    {2, "mixed", {nullptr, 0, 0}, {kR1C2Result, 1, 0}},
    {3, "big", {kR1C3Args, 1, 0}, {kR1C3Result, 1, 0}},
};

static const EdgeResourceSpec kResources[] = {
    {0, "relay1", kR0Commands, 1, kR0Events, 1, {kR0State, 1, 1}},
    {1, "types", kR1Commands, 3, nullptr, 0, {nullptr, 0, 0}},
};

// What the field table cannot say: the values of an enum, the fields of an object, the items of an array.
static const char* const kR1C1EValues[] = {"off", "auto", "on"};
static const EdgeFieldSpec kR1C1ArrItem = {0, EdgeT_I16, 0, 0, nullptr};
static const EdgeFieldSpec kR1C1ObjFields[] = {{1, EdgeT_I32, 0, 0, "x"}, {2, EdgeT_Str, 0, 16, "label"}};
static const EdgeFieldDetail kDetails[] = {
    {&kR1C1Fields[16], kR1C1EValues, 3, {nullptr, 0, 0}, nullptr},
    {&kR1C1Fields[17], nullptr, 0, {nullptr, 0, 0}, &kR1C1ArrItem},
    {&kR1C1Fields[18], nullptr, 0, {kR1C1ObjFields, 2, 0}, nullptr},
};
}  // namespace detail

constexpr EdgeProfileRef kProfile{901u, 1u, {0xf5, 0x7b, 0x1e, 0x6e, 0x36, 0x91, 0x4e, 0xe9}, detail::kResources, 2,
                                  detail::kDetails, 3};

// Numbering (the same in dynamic mode, where the document declares relay1 then types, echo, mixed, big in order).
constexpr uint8_t kRelay1 = 0, kSetRelay = 1, kButtonPressed = 1;
constexpr uint8_t kTypes = 1, kEcho = 1, kMixed = 2, kBig = 3;

// The pinned hashes of the server's profiles (PORTING.md section 4).
static const char* const kHash901 = "f57b1e6e36914ee9";
static const char* const kHash902 = "c9d48d72082ddb82";

}  // namespace Conformance901

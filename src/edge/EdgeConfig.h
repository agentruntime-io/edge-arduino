// AgentRuntime Edge device library - build configuration.
// SPDX-License-Identifier: MIT
//
// EDGE_WITH_JSON says whether the JSON (full) build's sources compile. Arduino builds compile every .cpp of a
// library and pass none of the sketch's #defines to them, so the JSON sources are wrapped in #if EDGE_WITH_JSON and
// the switch follows whether ArduinoJson is on the include path. Only AgentRuntimeEdge.h (the full build) includes
// ArduinoJson unconditionally; a sketch that includes only AgentRuntimeEdgeLite.h never makes the builder add it, so
// the JSON sources compile to nothing (compact protocol spec 6.2). EDGE_NO_JSON makes that absolute.
#pragma once

#if defined(EDGE_NO_JSON)
#define EDGE_WITH_JSON 0
#elif defined(__has_include)
#if __has_include(<ArduinoJson.h>)
#define EDGE_WITH_JSON 1
#else
#define EDGE_WITH_JSON 0
#endif
#else
#define EDGE_WITH_JSON 1
#endif

// Largest frame this build sends or accepts. The protocol allows 64 KB; boards with little RAM build with a lower cap
// so that an oversized hello fails before connecting (InvalidCapabilities) instead of running out of memory. Default
// 16 KB on RP2040 (Pico W, Pico 2 W), 8 KB on ESP8266, 64 KB elsewhere. Override with -DEDGE_MAX_FRAME_BYTES=<bytes>.
#ifndef EDGE_MAX_FRAME_BYTES
#if defined(ARDUINO_ARCH_RP2040)
#define EDGE_MAX_FRAME_BYTES (16 * 1024)
#elif defined(ARDUINO_ARCH_ESP8266)
#define EDGE_MAX_FRAME_BYTES (8 * 1024)
#else
#define EDGE_MAX_FRAME_BYTES (64 * 1024)
#endif
#endif
static_assert(EDGE_MAX_FRAME_BYTES >= 1024 && EDGE_MAX_FRAME_BYTES <= 64 * 1024,
              "EDGE_MAX_FRAME_BYTES must be between 1 KB and the protocol's 64 KB");

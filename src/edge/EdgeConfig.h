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

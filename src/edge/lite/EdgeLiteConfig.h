// AgentRuntime Edge Lite - sizes and switches. Define any of these before #include <AgentRuntimeEdgeLite.h> (the
// Lite build is header-only, so the sketch's #defines apply). Every translation unit of a sketch must see the same
// values.
#pragma once

// Log text: 0 none, 1 errors (as codes), 2 warnings, 3 info, 4 debug (compact protocol spec 6.5 S1).
#ifndef EDGE_LOG_LEVEL
#define EDGE_LOG_LEVEL 1
#endif
// Declarations (dynamic description) and profile handlers.
#ifndef EDGE_LITE_MAX_RESOURCES
#define EDGE_LITE_MAX_RESOURCES 4
#endif
#ifndef EDGE_LITE_MAX_COMMANDS
// All resources together. (No comment after a #define here: some cores preprocess with comments kept, and these
// values are pasted into the class name.)
#define EDGE_LITE_MAX_COMMANDS 16
#endif
#ifndef EDGE_LITE_MAX_EVENTS
// All resources together.
#define EDGE_LITE_MAX_EVENTS 16
#endif
// Largest frame body this device accepts (hello max_rx): the relay never sends more (spec 3.8).
#ifndef EDGE_LITE_MAX_RX
#if defined(ARDUINO_ARCH_ESP8266)
#define EDGE_LITE_MAX_RX 1024
#elif defined(ARDUINO_ARCH_RP2040)
#define EDGE_LITE_MAX_RX 4096
#else
#define EDGE_LITE_MAX_RX 8192
#endif
#endif
// Send buffer: the largest frame this device sends (the hello with a capability document is the largest).
#ifndef EDGE_LITE_TX
#define EDGE_LITE_TX 768
#endif
// RAM outbox: records and the largest payload of one record.
#ifndef EDGE_LITE_OUTBOX_RECORDS
#define EDGE_LITE_OUTBOX_RECORDS 16
#endif
#ifndef EDGE_LITE_RECORD_BYTES
#define EDGE_LITE_RECORD_BYTES 48
#endif
// Command answers remembered for dedupe and recheck, and the result bytes kept with each.
#ifndef EDGE_LITE_ANSWERS
#define EDGE_LITE_ANSWERS 32
#endif
#ifndef EDGE_LITE_RESULT_INLINE
#define EDGE_LITE_RESULT_INLINE 24
#endif
// The values a command handler can fill (EdgeResult). A result that does not fit is answered result_truncated.
#ifndef EDGE_LITE_RESULT_BYTES
#define EDGE_LITE_RESULT_BYTES 96
#endif
// Latest reported state per resource (encoded).
#ifndef EDGE_LITE_STATE_BYTES
#define EDGE_LITE_STATE_BYTES 48
#endif
// Heartbeat asked for in hello (seconds; 0 = the router's default, 120).
#ifndef EDGE_LITE_HEARTBEAT_S
#define EDGE_LITE_HEARTBEAT_S 0
#endif

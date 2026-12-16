// The host conformance client's test device on the Lite build (compact codec, edge/lite/EdgeCore.h) over
// HostWsTransport: `host_client --codec compact`. The device itself is demo_device.h, the same source as the full
// build's. Lite keeps no journal, so the reliability device (--reliability) is not here.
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

#include "HostWsTransport.h"
#include "edge/lite/EdgeCore.h"
#include "demo_device.h"

#ifdef ARDUINOJSON_VERSION
#error "the Lite device must not include ArduinoJson"
#endif

int runLite(const HostClientOptions& o) {
  if (o.reliability) {
    printf("[client] the Lite build keeps no journal: the reliability device (--reliability) runs on the full build "
           "only (--codec json)\n");
    return 0;
  }
  static HostWsTransport transport;
  static EdgeClient edge(transport);  // static: tens of KB with these settings
  edge.setFirmwareVersion("host-lite-1.0");
  printf("[client] Lite build, %s, max_rx %d\n", o.profile ? "profile" : "dynamic description", o.maxRx ? o.maxRx : EDGE_LITE_MAX_RX);
  return runDemo(edge, o, [&] { edge.begin(o.key.c_str(), o.host.c_str(), (uint16_t)o.port); });
}

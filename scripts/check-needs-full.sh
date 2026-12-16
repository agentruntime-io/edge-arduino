#!/usr/bin/env bash
# What only the full build has must not compile with the Lite header, and the compiler must say which header to use.
# Every snippet below is compiled twice: with the full build's header it must compile, with Lite's it must fail with
# the message. Also: both headers in one sketch is an error, in either order.
#   scripts/check-needs-full.sh
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
source "$ROOT/scripts/host-env.sh"
DIR="$ROOT/build/needs-full"
mkdir -p "$DIR"
FAILED=0
COUNT=0

compile() {  # compile <file>: output in $DIR/out.txt
  "$CXX" $CXXFLAGS -Wno-unused -fsyntax-only -I "$ROOT/src" -I "$ROOT/test/host" -I "$ARDUINOJSON_DIR" -I "$MBEDTLS_INC" "$1" > "$DIR/out.txt" 2>&1
}

check() {  # check "<what>" "<statements>"
  COUNT=$((COUNT + 1))
  for build in full lite; do
    {
      [ "$build" = full ] && printf '#include "edge/EdgeClient.h"\n#include "edge/EdgeOta.h"\n#include "FakeStore.h"\n#include "FakeOtaPlatform.h"\n#include "HostHttpClient.h"\n' \
                          || printf '#include "edge/lite/EdgeCore.h"\nstruct FakeStore {}; struct FakeOtaPlatform {}; struct HostHttpClient {}; struct HostFileKeyStore { HostFileKeyStore(const char*) {} };\n'
      printf '#include "FakeTransport.h"\nFakeTransport t; EdgeClient edge(t); static FakeStore store; static FakeOtaPlatform ota; static HostHttpClient http; static HostFileKeyStore keys("k");\n'
      printf 'bool handler(const EdgeArgs&, EdgeResult&) { return true; }\nvoid setup() { auto& dev = edge.device("dev"); EdgeFields<16> f; int pin = 2; (void)pin;\n%s\n}\n' "$2"
    } > "$DIR/snippet.cpp"
    if [ "$build" = full ]; then
      compile "$DIR/snippet.cpp" || { echo "FAIL $1: does not compile with the full build"; head -20 "$DIR/out.txt"; FAILED=1; }
    elif compile "$DIR/snippet.cpp"; then
      echo "FAIL $1: compiles with the Lite header"; FAILED=1
    elif ! grep -q 'AgentRuntimeEdge\.h' "$DIR/out.txt"; then
      echo "FAIL $1: the Lite error does not name AgentRuntimeEdge.h"; head -20 "$DIR/out.txt"; FAILED=1
    else
      echo "PASS $1"
    fi
  done
}

# Over-the-air updates
check "enableOta" 'edge.enableOta("pump", "key", 1, ota);'
check "addOtaKey" 'edge.addOtaKey("key");'
check "onOta" 'edge.onOta([](const EdgeOtaOffer&) { return true; });'
# Provisioning and key rotation
check "beginProvisioned" 'edge.beginProvisioned("arp", "hw", keys, http);'
check "useKeyStore" 'edge.useKeyStore(keys);'
check "forgetStoredKey" 'edge.forgetStoredKey();'
check "rotatesKeys" 'edge.rotatesKeys();'
check "enrollmentPending" 'edge.enrollmentPending();'
# Stores, the command journal, persistent events
check "useStore" 'edge.useStore(store);'
check "wipeDurableStore" 'edge.wipeDurableStore();'
check "setJournalSlots" 'edge.setJournalSlots(4);'
check "setOutboxCapacity" 'edge.setOutboxCapacity(8, 1024, 4);'
check "onInterrupted" 'edge.onInterrupted([](const EdgeInterrupted&, EdgeResult&) { return EdgeVerdict::Unknown; });'
check "storageHealthJson" 'edge.storageHealthJson();'
check "outbox counters" 'edge.outboxRam(); edge.droppedTotal();'
check "journalId" 'edge.journalId();'
check "tracking" 'EdgeCommandOptions o; o.tracking = "persistent";'
check "persistent events" 'EdgeEventOptions o; o.durability = EdgeDurability::Persistent;'
check "fallbackRam" 'EdgeEventOptions o; o.fallbackRam = true;'
check "overflow" 'EdgeEventOptions o; o.overflow = EdgeOverflow::DropNewest;'
check "maxAgeS" 'EdgeEventOptions o; o.maxAgeS = 60;'
check "stateHistory" 'dev.stateHistory(EdgeStateHistory::Ram);'
check "an event's key" 'dev.emit("pressed", f, "press-1");'
check "an event's key, by number" 'edge.emit(0, 1, f, "press-1");'
# Information only the full build keeps
check "pending" 'edge.pending("dev", "set");'
check "endpointId" 'edge.endpointId();'
check "capabilityDocument" 'edge.capabilityDocument();'
# Handlers with captures
check "a capturing command handler" 'dev.command("set", "{}", "final", [pin](const EdgeArgs&, EdgeResult&) { return pin > 0; });'
check "a capturing desired handler" 'dev.onDesired([pin](const EdgeArgs&, EdgeResult&) { return pin > 0; });'
check "a capturing profile handler" 'edge.onCommand(0, 1, [pin](const EdgeArgs&, EdgeResult&) { return pin > 0; });'
check "a capturing status handler" 'edge.onStatus([pin](EdgeStatus, const char*) { (void)pin; });'

for order in "edge/EdgeClient.h edge/lite/EdgeCore.h" "edge/lite/EdgeCore.h edge/EdgeClient.h"; do
  COUNT=$((COUNT + 1))
  printf '#include "%s"\n' $order > "$DIR/snippet.cpp"
  if ! compile "$DIR/snippet.cpp" && grep -q 'not both' "$DIR/out.txt"; then echo "PASS both headers ($order)"
  else echo "FAIL both headers ($order)"; head -5 "$DIR/out.txt"; FAILED=1; fi
done
rm -rf "$DIR"
echo "$COUNT checks"
exit $FAILED

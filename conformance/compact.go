package main

// -compact: the codec checks C1-C11 of the compact protocol spec (section 12), run once per codec where they apply.
// The client is started (or the operator asked to start it) once per phase, with flags that make it the device the
// phase needs (PORTING.md section 4, "Codec checks"):
//
//	phase      client flags                                         checks
//	profile    --compact-checks --profile 901 --max-rx 1024         C1, C3, C6, C11, C10, C9, C2 (compact)
//	dynamic    --compact-checks                                     C7 (compact only)
//	mismatch   --profile 901 --profile-hash 0000000000000000        C4
//	unknown    --profile 999                                        C5
//	records    --reliability --store DIR                            C8
//
// --compact-checks adds resource "types" to the base test device: echo (every field type; answers its args as the
// result), mixed (answers {"n": 1} plus an undeclared field) and big {bytes} (answers a string of that many bytes),
// declared in that order. Each phase ends with close revoked.

import (
	"bytes"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"math/big"
	"net"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/agentruntime-io/agentruntime-mcp-go/relay/edgecodec"
)

const numCompactChecks = 11

// compactOnly are the checks that do not apply to the JSON codec.
var compactOnly = map[int]bool{2: true, 7: true}

// echoArgs exercise every field type of profile 901 (types/echo): exact in binary floats, integers at their limits.
const echoArgs = `{"b":true,"i":-70000,"i8":-128,"i16":-32768,"i32":-2147483648,"i64":-9007199254740993,"u":70000,"u8":255,` +
	`"u16":65535,"u32":4294967295,"u64":18446744073709551615,"f":1.5,"f32":-2.25,"f64":0.1,"s":"héllo","by":"AAEC/w==",` +
	`"e":"auto","arr":[1,-2,300],"obj":{"x":-7,"label":"in"},"any":{"k":[1,"two",null,true]}}`

type compactAbort string

type compactRun struct {
	s      *session
	cfg    config
	srv    *server
	codec  string
	checks [numCompactChecks + 1]*check
	na     [numCompactChecks + 1]bool

	mu    sync.Mutex
	epoch int64
	seq   int64
}

// cconn is one connection of a -compact phase, its frames routed.
type cconn struct {
	r       *compactRun
	c       *conn
	n       int
	hello   map[string]json.RawMessage
	doc     *document
	epoch   int64
	boot    int64
	answers chan inFrame // ack, outcome, stage, and errors that name a command
	errs    chan inFrame // errors that name nothing
	closed  chan struct{}

	mu     sync.Mutex
	hold   bool // do not ack records
	frames []inFrame
}

func (s *session) executeCompact(ln net.Listener) (code int) {
	stop := s.serve(ln)
	defer stop()
	r := newCompactRun(s)
	fmt.Printf("Edge conformance server: codec checks C1-C11%s\n  URL: ws://%s%s\n  key: %s\n  profiles: 901 hash %s, 902 hash %s\n\n",
		s.codecTitle(), ln.Addr(), s.cfg.path, s.cfg.key, pinnedProfileHashes[901], pinnedProfileHashes[902])
	defer func() {
		if r.report() > 0 {
			code = 1
		}
	}()
	r.runAll()
	return 0
}

func newCompactRun(s *session) *compactRun {
	r := &compactRun{s: s, cfg: s.cfg, srv: s.srv, codec: s.cfg.codec}
	if r.codec != codecJSON && r.codec != codecCompact {
		r.codec = codecCompact
	}
	titles := []string{"",
		"The codec is picked from the first frame; a frame of the other codec mid-session is refused",
		"A bad length, or an extended length on a non-MCP frame, gets invalid_frame and a close",
		"A profile hello is accepted; numbering comes from the profile",
		"A wrong profile hash gets profile_mismatch and a close; the client waits before the next attempt",
		"An unknown profile gets unknown_profile",
		"Typed args round trip for every field type; a missing required field is refused invalid_args",
		"Dynamic mode: CBOR with text keys; numbering follows the document's order",
		"Event ids with and without full_id; event_ack ranges and refusals; time unknown after a restart",
		"Heartbeat: pings after H of silence; reconnects after H + 30 s without a pong",
		"max_rx: 40 recheck items to a 1024-byte client arrive split, and all are answered",
		"Mixed result keys are accepted; an oversized result is truncated (result_truncated)",
	}
	for i := 1; i <= numCompactChecks; i++ {
		r.checks[i] = &check{title: titles[i]}
		if compactOnly[i] && r.codec == codecJSON {
			r.na[i] = true
		}
	}
	return r
}

// runAll runs the phases of this codec.
func (r *compactRun) runAll() {
	r.phase("profile", r.phaseProfile)
	if r.codec == codecCompact {
		r.phase("dynamic", r.phaseDynamic)
	}
	r.phase("mismatch", func() {
		r.phaseRefusal(4, "profile_mismatch", "--profile", "901", "--profile-hash", "0000000000000000")
	})
	r.phase("unknown", func() { r.phaseRefusal(5, "unknown_profile", "--profile", "999") })
	r.phase("records", r.phaseRecords)
}

func (r *compactRun) logf(format string, args ...any) { r.s.logf(format, args...) }

// phase runs one phase; an abort (the client did not come, or stopped answering) ends only that phase.
func (r *compactRun) phase(name string, fn func()) {
	r.logf("--- phase %s ---", name)
	defer func() {
		if p := recover(); p != nil {
			switch a := p.(type) {
			case compactAbort:
				r.logf("phase %s ended early: %s", name, string(a))
			case relAbort:
				r.logf("phase %s ended early: %s", name, string(a))
			default:
				panic(p)
			}
		}
		r.endPhase()
	}()
	fn()
}

func (r *compactRun) abort(c *check, format string, args ...any) {
	c.fail(format, args...)
	panic(compactAbort(fmt.Sprintf(format, args...)))
}

// endPhase stops the client: revoked for whatever connects next, the client stopped, the queues emptied.
func (r *compactRun) endPhase() {
	r.srv.mu.Lock()
	r.srv.revoked = true
	r.srv.mu.Unlock()
	r.s.stopClient()
	time.Sleep(300 * time.Millisecond)
	r.srv.mu.Lock()
	r.srv.revoked = false
	r.srv.plan = nil
	r.srv.mu.Unlock()
	for {
		select {
		case c := <-r.srv.conns:
			c.closeRevoked()
			continue
		case <-r.srv.attempts:
			continue
		default:
		}
		return
	}
}

// revoke ends the phase on cc: close revoked, so a client the operator started stops by itself.
func (r *compactRun) revoke(cc *cconn) {
	r.srv.mu.Lock()
	r.srv.revoked = true
	r.srv.mu.Unlock()
	_ = cc.c.send(map[string]any{"v": protoV, "type": "close", "reason": "revoked"})
	time.Sleep(200 * time.Millisecond)
	cc.c.closeRevoked()
}

func (r *compactRun) nextSeq() int64 {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.seq++
	return r.seq
}

// next waits for the client's next connection and its hello. The hello is answered with welcome (extra fields from
// extra, which sees the connection) unless it was refused; then cc.c.refusedCode() says why.
func (r *compactRun) next(wait time.Duration, c *check, extra func(*cconn) map[string]any) *cconn {
	conn, ok := r.s.waitConn(wait)
	if !ok {
		r.abort(c, "the client did not connect within %s", wait)
	}
	cc := &cconn{r: r, c: conn, answers: make(chan inFrame, 512), errs: make(chan inFrame, 64), closed: make(chan struct{})}
	hello := make(chan inFrame, 4)
	go cc.route(hello)
	var h inFrame
	select {
	case h = <-hello:
	case <-cc.closed:
		if conn.refusedCode() != "" {
			return cc
		}
		r.abort(c, "the connection closed before hello")
	case <-time.After(10 * time.Second):
		r.abort(c, "no hello within 10 s of connecting")
	}
	cc.hello = h.m
	doc, problems := parseDocument(conn.capabilities(h.m))
	if problems != nil {
		_ = conn.send(errFrame("invalid_capabilities", strings.Join(problems, "; "), ""))
		r.abort(c, "capability document: %s", strings.Join(problems, "; "))
	}
	cc.doc = doc
	var dev struct {
		Boot int64 `json:"boot"`
	}
	_ = json.Unmarshal(h.m["device"], &dev)
	cc.boot = dev.Boot
	accepted := map[string][]string{}
	for _, res := range doc.Resources {
		accepted[res.Key] = sortedKeys(res.Commands)
	}
	r.mu.Lock()
	r.epoch++
	cc.epoch = r.epoch
	r.mu.Unlock()
	welcome := map[string]any{"v": protoV, "type": "welcome", "endpoint_id": r.cfg.endpointID, "epoch": cc.epoch, "generation": 1,
		"accepted": accepted, "pending": map[string]any{}, "queued": 0,
		"limits": map[string]any{"events_per_s": eventRate, "event_burst": eventBurst, "replay_per_s": replayRate, "replay_burst": replayBurst, "event_window": eventWindow}}
	if extra != nil {
		for k, v := range extra(cc) {
			welcome[k] = v
		}
	}
	if err := conn.send(welcome); err != nil {
		r.abort(c, "could not send welcome: %v", err)
	}
	r.logf("hello (%s codec, %s) answered with welcome epoch %d", conn.codecName(), helloKind(conn), cc.epoch)
	return cc
}

func helloKind(c *conn) string {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.profile != nil {
		return fmt.Sprintf("profile %d", c.profile.number)
	}
	return "capability document"
}

func (cc *cconn) route(hello chan inFrame) {
	defer close(cc.closed)
	for f := range cc.c.frames {
		if f.perr != nil {
			continue
		}
		cc.mu.Lock()
		cc.frames = append(cc.frames, f)
		hold := cc.hold
		cc.mu.Unlock()
		switch f.typ {
		case "hello":
			hello <- f
		case "ack", "outcome", "stage":
			cc.answers <- f
		case "error":
			if str(f.m["id"]) != "" || !absent(f.m["seq"]) {
				cc.answers <- f
			} else {
				select {
				case cc.errs <- f:
				default:
				}
			}
		case "event", "events_dropped":
			if !hold {
				_ = cc.c.send(map[string]any{"v": protoV, "type": "event_ack", "ids": []string{str(f.m["id"])}})
			}
		case "state":
			if string(f.m["history"]) == "true" && !hold {
				_ = cc.c.send(map[string]any{"v": protoV, "type": "event_ack", "ids": []string{str(f.m["id"])}})
			}
		}
	}
}

func (cc *cconn) setHold(v bool) {
	cc.mu.Lock()
	cc.hold = v
	cc.mu.Unlock()
}

// seen returns the frames of type typ received so far.
func (cc *cconn) seen(typ string) []inFrame {
	cc.mu.Lock()
	defer cc.mu.Unlock()
	var out []inFrame
	for _, f := range cc.frames {
		if f.typ == typ {
			out = append(out, f)
		}
	}
	return out
}

// command sends a command and returns its id.
func (cc *cconn) command(resource, name string, args json.RawMessage) (string, int64) {
	id, seq := newID("cmd_"), cc.r.nextSeq()
	_ = cc.c.send(map[string]any{"v": protoV, "type": "command", "id": id, "seq": seq, "epoch": cc.epoch, "resource": resource,
		"command": name, "args": args, "ttl_ms": 10000})
	return id, seq
}

// answer waits for the ack, outcome or refusal of id (stages skipped).
func (cc *cconn) answer(id string, d time.Duration) (inFrame, bool) {
	deadline := time.After(d)
	for {
		select {
		case f := <-cc.answers:
			if str(f.m["id"]) == id && f.typ != "stage" {
				return f, true
			}
		case <-deadline:
			return inFrame{}, false
		case <-cc.closed:
			return inFrame{}, false
		}
	}
}

// call sends a command and waits for its answer.
func (cc *cconn) call(resource, name, args string) (inFrame, bool) {
	id, _ := cc.command(resource, name, json.RawMessage(args))
	return cc.answer(id, 10*time.Second)
}

// ---------------------------------------------------------------------------------------------------------------
// Phase "profile": C1, C3, C6, C11, C10, C9 and C2.

func (r *compactRun) phaseProfile() {
	r.s.startClient("--compact-checks", "--profile", "901", "--max-rx", "1024")
	c1, c3 := r.checks[1], r.checks[3]
	cc := r.next(r.cfg.firstWait, c3, nil)
	if code := cc.c.refusedCode(); code != "" {
		r.abort(c3, "the hello with profile 901 was refused %s (send the pinned hash %s)", code, pinnedProfileHashes[901])
	}
	r.firstFrame(c1, cc.c)
	r.checkProfileHello(c3, cc)
	r.checkTyped(r.checks[6], cc)
	r.checkResults(r.checks[11], cc)
	cc = r.checkOtherCodec(c1, cc)
	cc = r.checkSplitAndHeartbeat(cc)
	if r.codec == codecCompact {
		cc = r.checkBadFrames(r.checks[2], cc)
	}
	r.revoke(cc)
}

// firstFrame (C1): the client's first frame is a hello in the codec of the pass, and the server sent nothing before.
func (r *compactRun) firstFrame(c *check, cn *conn) {
	cn.mu.Lock()
	text, b0, before, codec := cn.firstText, cn.firstByte, cn.sentBefore, cn.codec
	cn.mu.Unlock()
	switch {
	case codec != r.codec:
		c.fail("the first frame picked %s; this pass expects %s (start the client with --codec %s)", codec, r.codec, r.codec)
	case r.codec == codecCompact && (text || b0 != edgecodec.OpHello):
		c.fail("the first frame is not a binary compact hello (0x01)")
	case r.codec == codecJSON && (!text || b0 != '{'):
		c.fail("the first frame is not a JSON text frame")
	default:
		c.note("the first frame is a %s hello; the server sent nothing before it (%d frames)", codec, before)
	}
	if before != 0 {
		c.fail("the server sent %d frames before the hello", before)
	}
}

// checkProfileHello (C3): profile 901 accepted; a command, an event and a state in the profile's numbering.
func (r *compactRun) checkProfileHello(c *check, cc *cconn) {
	cc.c.mu.Lock()
	prof := cc.c.profile
	cc.c.mu.Unlock()
	if prof == nil || prof.number != 901 {
		c.fail("the hello carried no profile (start the client with --profile 901)")
	} else {
		c.note("hello with profile 901 version 1 hash %s accepted", prof.hash)
	}
	a, ok := cc.call("relay1", "set_relay", `{"on":true}`)
	switch {
	case !ok:
		c.fail("no answer to set_relay {\"on\":true} within 10 s")
	case a.typ != "ack" || str(a.m["status"]) != "done" || !jsonEqual(a.m["result"], json.RawMessage(`{"relay":true}`)) || string(a.m["result_truncated"]) == "true":
		c.fail("set_relay {\"on\":true} answered %s; want ack done with result {\"relay\":true}", compact(mustJSON(a.m)))
	default:
		c.note("set_relay (resource 0, command 1, fixed args) answered %s", compact(a.m["result"]))
	}
	deadline := time.Now().Add(10 * time.Second)
	for time.Now().Before(deadline) && (len(cc.seen("event")) == 0 || len(cc.seen("state")) == 0) {
		time.Sleep(100 * time.Millisecond)
	}
	if ev := cc.seen("event"); len(ev) == 0 {
		c.fail("no event within 10 s of the welcome (the test device presses its button after every welcome)")
	} else {
		c.note("event %s/%s payload %s", str(ev[0].m["resource"]), str(ev[0].m["event"]), compact(ev[0].m["payload"]))
	}
	if st := cc.seen("state"); len(st) == 0 {
		c.fail("no state within 10 s of the welcome (the test device reports its state after every welcome)")
	} else {
		c.note("state of %s: %s", str(st[0].m["resource"]), compact(st[0].m["state"]))
	}
	cc.c.mu.Lock()
	bad := append([]string(nil), cc.c.badFrames...)
	cc.c.mu.Unlock()
	for _, b := range bad {
		c.fail("a frame the profile's numbering could not read: %s", b)
	}
}

// checkTyped (C6): types/echo round trips every field type; a missing required field is refused invalid_args.
func (r *compactRun) checkTyped(c *check, cc *cconn) {
	a, ok := cc.call("types", "echo", echoArgs)
	switch {
	case !ok:
		c.fail("no answer to types/echo within 10 s (start the client with --compact-checks)")
	case a.typ != "ack" || str(a.m["status"]) != "done":
		c.fail("types/echo answered %s; want ack done", compact(mustJSON(a.m)))
	case !jsonEqual(a.m["result"], json.RawMessage(echoArgs)):
		c.fail("types/echo answered %s; want its args back: %s", compact(a.m["result"]), echoArgs)
	default:
		c.note("types/echo: all 20 fields (bool, int*, uint*, float*, string, bytes, enum, array, object, any) came back equal")
		if r.codec == codecCompact {
			if ints, texts, ok := cborKeyKinds(ackResult(a.raw)); !ok || texts > 0 || ints == 0 {
				c.fail("the echo result is not a typed map (field numbers as keys): %d number keys, %d text keys", ints, texts)
			}
		}
	}
	// The required field b is left out. A compact frame cannot be encoded without it, so the args are written by hand.
	id, seq := newID("cmd_"), r.nextSeq()
	if r.codec == codecCompact {
		js, _ := json.Marshal(map[string]any{"v": protoV, "type": "command", "id": id, "seq": seq, "epoch": cc.epoch, "resource": "types",
			"command": "echo", "args": json.RawMessage(echoArgs), "ttl_ms": 10000})
		cc.c.mu.Lock()
		cs := cc.c.cs
		cc.c.mu.Unlock()
		frames, err := cs.Encode(js)
		if err != nil || len(frames) != 1 || len(frames[0]) < 24 {
			c.fail("could not build the echo frame: %v", err)
			return
		}
		r.srv.noteSeq(seq, id)
		f := append([]byte(nil), frames[0][:24]...)
		f = append(f, 0xA1, 0x02, 0x05) // args {2: 5}: i = 5, b missing
		binary.BigEndian.PutUint16(f[1:3], uint16(len(f)-3))
		_ = cc.c.sendRaw(f, false)
	} else {
		_ = cc.c.send(map[string]any{"v": protoV, "type": "command", "id": id, "seq": seq, "epoch": cc.epoch, "resource": "types",
			"command": "echo", "args": map[string]any{"i": 5}, "ttl_ms": 10000})
	}
	a, ok = cc.answer(id, 10*time.Second)
	switch {
	case !ok:
		c.fail("no answer to types/echo without its required field b")
	case a.typ != "error" || str(a.m["code"]) != "invalid_args":
		c.fail("types/echo without its required field b answered %s; want error invalid_args (not executed)", compact(mustJSON(a.m)))
	default:
		c.note("types/echo without the required field b: refused invalid_args")
	}
}

// checkResults (C11): mixed result keys; an oversized result truncated.
func (r *compactRun) checkResults(c *check, cc *cconn) {
	a, ok := cc.call("types", "mixed", `{}`)
	var res map[string]json.RawMessage
	if ok {
		_ = json.Unmarshal(a.m["result"], &res)
	}
	switch {
	case !ok:
		c.fail("no answer to types/mixed within 10 s")
	case a.typ != "ack" || str(a.m["status"]) != "done" || string(res["n"]) != "1" || len(res) < 2:
		c.fail("types/mixed answered %s; want ack done with {\"n\":1} and an undeclared field", compact(mustJSON(a.m)))
	default:
		c.note("types/mixed: result %s accepted (declared n and undeclared fields)", compact(a.m["result"]))
		if r.codec == codecCompact {
			if ints, texts, ok := cborKeyKinds(ackResult(a.raw)); !ok || ints == 0 || texts == 0 {
				c.fail("the mixed result should carry field numbers and names: %d number keys, %d text keys", ints, texts)
			}
		}
	}
	a, ok = cc.call("types", "big", `{"bytes":70000}`)
	switch {
	case !ok:
		c.fail("no answer to types/big {\"bytes\":70000} within 10 s")
	case a.typ != "ack" || string(a.m["result_truncated"]) != "true" || !absent(a.m["result"]):
		c.fail("types/big {\"bytes\":70000} answered %s; want an ack with result_truncated: true and no result (larger than any frame)",
			compact(mustJSON(trimResult(a.m))))
	default:
		c.note("types/big 70000 bytes: ack %s with result_truncated", str(a.m["status"]))
	}
}

func trimResult(m map[string]json.RawMessage) map[string]json.RawMessage {
	out := map[string]json.RawMessage{}
	for k, v := range m {
		if len(v) > 200 {
			v = json.RawMessage(strconv.Quote(fmt.Sprintf("<%d bytes>", len(v))))
		}
		out[k] = v
	}
	return out
}

// checkOtherCodec (C1): a command in the other codec mid-session is not executed; the client closes the connection
// (or refuses the frame, or ignores it). Returns the connection to go on with.
func (r *compactRun) checkOtherCodec(c *check, cc *cconn) *cconn {
	id, seq := newID("cmd_"), r.nextSeq()
	cmd := map[string]any{"v": protoV, "type": "command", "id": id, "seq": seq, "epoch": cc.epoch, "resource": "relay1",
		"command": "set_relay", "args": map[string]any{"on": false}, "ttl_ms": 10000}
	js, _ := json.Marshal(cmd)
	if r.codec == codecCompact {
		_ = cc.c.sendRaw(js, true)
	} else {
		scratch := edgecodec.NewSession()
		scratch.SetTable(builtinProfiles[901].table)
		frames, err := scratch.Encode(js)
		if err != nil {
			c.fail("could not encode the compact command: %v", err)
			return cc
		}
		_ = cc.c.sendRaw(frames[0], false)
	}
	r.srv.noteSeq(seq, id)
	a, answered := cc.answer(id, 5*time.Second)
	var closed bool
	select {
	case <-cc.closed:
		closed = true
	default:
	}
	var refusals []string
	for _, e := range drain(cc.errs) {
		refusals = append(refusals, str(e.m["code"]))
	}
	switch {
	case answered && a.typ == "ack":
		c.fail("a command sent in the other codec (%s) was executed: %s", other(r.codec), compact(mustJSON(a.m)))
	case closed:
		c.note("a command in the other codec: not executed, the client closed the connection %v", refusals)
	case len(refusals) > 0:
		c.note("a command in the other codec: not executed, refused %v (the relay would close; a client may keep the connection)", refusals)
	default:
		c.note("a command in the other codec: not executed, ignored")
	}
	if !closed {
		cc.c.kill()
	}
	return r.next(70*time.Second, c, nil)
}

func other(codec string) string {
	if codec == codecCompact {
		return codecJSON
	}
	return codecCompact
}

func drain(ch chan inFrame) []inFrame {
	var out []inFrame
	for {
		select {
		case f := <-ch:
			out = append(out, f)
		default:
			return out
		}
	}
}

// checkSplitAndHeartbeat runs C10 and C9 on one connection: the welcome carries 40 recheck items (split to max_rx)
// and heartbeat_s 30; after the answers the server falls silent.
func (r *compactRun) checkSplitAndHeartbeat(cc *cconn) *cconn {
	c10, c9 := r.checks[10], r.checks[9]
	h := r.cfg.c9Heartbeat
	var ids []string
	cc.c.kill()
	cc = r.next(70*time.Second, c10, func(n *cconn) map[string]any {
		var items []map[string]any
		base := r.nextSeq() + 1000
		for i := 0; i < 40; i++ {
			id := newID("cmd_")
			ids = append(ids, id)
			items = append(items, map[string]any{"id": id, "seq": base + int64(i), "generation": 1, "boot": n.boot, "tracking": "volatile"})
		}
		n.c.setMute(false)
		return map[string]any{"recheck": items, "heartbeat_s": int(h / time.Second)}
	})
	cc.c.setMute(true) // C9: from now on the server sends nothing but pongs
	cn := cc.c
	cn.mu.Lock()
	maxRx, maxBody, welcomes, rechecks := cn.maxRx, cn.maxBody, cn.sentFrames["welcome"], cn.sentFrames["recheck"]
	lastSent := cn.lastSent
	cn.mu.Unlock()
	// C10
	got := map[string]string{}
	deadline := time.After(15 * time.Second)
collect:
	for len(got) < len(ids) {
		select {
		case f := <-cc.answers:
			if f.typ == "outcome" {
				got[str(f.m["id"])] = str(f.m["status"])
			}
		case <-deadline:
			break collect
		case <-cc.closed:
			break collect
		}
	}
	switch {
	case maxRx != 1024:
		c10.fail("the hello said max_rx %d (start the client with --max-rx 1024)", maxRx)
	case rechecks == 0:
		c10.fail("the 40 items went in one frame")
	case maxBody > maxRx:
		c10.fail("a frame of %d bytes went to a client with max_rx %d", maxBody, maxRx)
	}
	missing, wrong := 0, 0
	for _, id := range ids {
		switch st, ok := got[id]; {
		case !ok:
			missing++
		case st != "not_executed":
			wrong++
		}
	}
	if missing > 0 {
		c10.fail("%d of 40 recheck items got no outcome within 15 s", missing)
	}
	if wrong > 0 {
		c10.fail("%d items it never saw (seq above any seen this boot) did not answer not_executed", wrong)
	}
	if !c10.failed {
		c10.note("40 items in %d welcome + %d recheck frames, largest %d bytes (max_rx %d); all 40 answered not_executed",
			welcomes, rechecks, maxBody, maxRx)
	}
	// C9: ping after H without a frame; answered once; then unanswered: the client drops after H + 30 s.
	if cn.appliedHeartbeat() != h {
		c9.fail("the welcome applied a heartbeat of %s, want %s", cn.appliedHeartbeat(), h)
	}
	p1, ok := waitPing(cn, 0, lastSent.Add(h+15*time.Second), cc.closed)
	if !ok {
		r.abort(c9, "no ping within %s of the last server frame (welcome.heartbeat_s %d)", h+15*time.Second, int(h/time.Second))
	}
	judgeSilence(c9, "the first ping", p1.silence, h)
	cn.setNoPong(true)
	var pongAt time.Time
	for wait := time.Now().Add(2 * time.Second); time.Now().Before(wait); time.Sleep(10 * time.Millisecond) {
		cn.mu.Lock()
		pongAt = cn.lastSent
		cn.mu.Unlock()
		if !pongAt.Before(p1.at) {
			break // the pong went out
		}
	}
	p2, ok := waitPing(cn, 1, pongAt.Add(h+15*time.Second), cc.closed)
	if !ok {
		r.abort(c9, "no second ping within %s of the pong", h+15*time.Second)
	}
	judgeSilence(c9, "the second ping", p2.silence, h)
	select {
	case <-cc.closed:
	case <-time.After(time.Until(pongAt.Add(h + heartbeatSlack + 20*time.Second))):
		r.abort(c9, "the client kept the connection %s after its unanswered ping (want a reconnect after H + 30 s without a frame)",
			time.Since(p2.at).Round(time.Second))
	}
	gone := time.Since(pongAt)
	cn.mu.Lock()
	by := cn.closedBy
	cn.mu.Unlock()
	switch want := h + heartbeatSlack; {
	case by != "":
		c9.fail("the server closed the connection (%s) before the client gave up", by)
	case gone < want-3*time.Second:
		c9.fail("the client dropped the connection %.1f s after the last server frame; want H + 30 s = %s", gone.Seconds(), want)
	case gone > want+10*time.Second:
		c9.fail("the client dropped the connection %.1f s after the last server frame; want H + 30 s = %s", gone.Seconds(), want)
	default:
		c9.note("pings after %.1f s and %.1f s of silence (H %s); with the second unanswered it dropped the connection %.1f s after the last frame",
			p1.silence.Seconds(), p2.silence.Seconds(), h, gone.Seconds())
	}
	next := r.next(70*time.Second, c9, nil)
	c9.note("reconnected")
	return next
}

func waitPing(cn *conn, idx int, until time.Time, closed chan struct{}) (pingSeen, bool) {
	for time.Now().Before(until) {
		if p := cn.pingLog(); len(p) > idx {
			return p[idx], true
		}
		select {
		case <-closed:
			return pingSeen{}, false
		case <-time.After(50 * time.Millisecond):
		}
	}
	return pingSeen{}, false
}

func judgeSilence(c *check, what string, silence, h time.Duration) {
	if silence < h-2*time.Second || silence > h+10*time.Second {
		c.fail("%s came after %.1f s without a server frame; want the heartbeat, %s", what, silence.Seconds(), h)
	}
}

// checkBadFrames (C2, compact): a frame with a wrong length, then an extended length on a non-MCP frame; each must
// make the client close the connection (an error invalid_frame first is recommended).
func (r *compactRun) checkBadFrames(c *check, cc *cconn) *cconn {
	cases := []struct {
		name  string
		frame []byte
	}{
		{"an event_ack whose length says 10 with 3 bytes following", []byte{edgecodec.OpEventAck, 0x00, 0x0A, 0x00, 0x00, 0x00}},
		{"an event_ack with the extended length (MCP frames only)", []byte{edgecodec.OpEventAck, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00}},
	}
	for _, tc := range cases {
		drain(cc.errs)
		_ = cc.c.sendRaw(tc.frame, false)
		var closed bool
		select {
		case <-cc.closed:
			closed = true
		case <-time.After(5 * time.Second):
		}
		var codes []string
		for _, e := range drain(cc.errs) {
			codes = append(codes, str(e.m["code"]))
		}
		saidInvalid := contains(codes, "invalid_frame")
		switch {
		case !closed:
			c.fail("%s: the connection stayed open (want invalid_frame and a close)", tc.name)
			cc.c.kill()
		case saidInvalid:
			c.note("%s: error invalid_frame, then the client closed", tc.name)
		default:
			c.note("%s: the client closed (without an error invalid_frame first)", tc.name)
		}
		cc = r.next(70*time.Second, c, nil)
	}
	return cc
}

// ---------------------------------------------------------------------------------------------------------------
// Phase "dynamic" (compact): C7.

func (r *compactRun) phaseDynamic() {
	c := r.checks[7]
	r.s.startClient("--compact-checks")
	cc := r.next(r.cfg.firstWait, c, nil)
	cc.c.mu.Lock()
	prof := cc.c.profile
	cc.c.mu.Unlock()
	if prof != nil {
		r.abort(c, "the hello carried profile %d (start the client without --profile)", prof.number)
	}
	table, err := edgecodec.DynamicTable(cc.c.capabilities(cc.hello))
	if err != nil {
		r.abort(c, "the capability document cannot be numbered: %v", err)
	}
	var order []string
	for _, res := range table.Resources {
		if res.Key == "types" {
			for _, cmd := range res.Commands {
				order = append(order, fmt.Sprintf("%s=%d", cmd.Name, cmd.ID))
			}
		}
	}
	if len(order) == 0 {
		r.abort(c, "the document has no resource types (start the client with --compact-checks)")
	}
	c.note("numbering from the document's order: types %s", strings.Join(order, ", "))
	if strings.Join(order, ",") != "echo=1,mixed=2,big=3" {
		c.fail("the types commands are declared as %v; the test device declares echo, mixed, big in that order", order)
	}
	a, ok := cc.call("types", "mixed", `{}`)
	var res map[string]json.RawMessage
	if ok {
		_ = json.Unmarshal(a.m["result"], &res)
	}
	if !ok || a.typ != "ack" || string(res["n"]) != "1" {
		c.fail("types/mixed (command 2 in the document's order) answered %s; want {\"n\":1,...}: the numbering differs",
			compact(mustJSON(a.m)))
	} else {
		c.note("command 2 (mixed) ran mixed")
	}
	a, ok = cc.call("types", "echo", echoArgs)
	switch {
	case !ok || a.typ != "ack" || !jsonEqual(a.m["result"], json.RawMessage(echoArgs)):
		c.fail("types/echo with text-keyed args answered %s; want its args back", compact(mustJSON(a.m)))
	default:
		if ints, texts, ok := cborKeyKinds(ackResult(a.raw)); !ok || ints > 0 || texts == 0 {
			c.fail("the echo result is not a CBOR map with text keys: %d number keys, %d text keys", ints, texts)
		} else {
			c.note("echo round trip with text keys (%d keys)", texts)
		}
	}
	deadline := time.Now().Add(10 * time.Second)
	for time.Now().Before(deadline) && len(cc.seen("event")) == 0 {
		time.Sleep(100 * time.Millisecond)
	}
	if ev := cc.seen("event"); len(ev) == 0 {
		c.fail("no event within 10 s of the welcome")
	} else if ints, texts, ok := cborKeyKinds(eventPayload(ev[0].raw)); !ok || ints > 0 || texts == 0 {
		c.fail("the event payload is not a CBOR map with text keys: %d number keys, %d text keys", ints, texts)
	} else {
		c.note("event payload with text keys: %s", compact(ev[0].m["payload"]))
	}
	r.revoke(cc)
}

// ---------------------------------------------------------------------------------------------------------------
// Phases "mismatch" and "unknown": C4 and C5.

func (r *compactRun) phaseRefusal(n int, want string, flags ...string) {
	c := r.checks[n]
	drain2(r.srv.attempts)
	r.s.startClient(flags...)
	cc := r.next(r.cfg.firstWait, c, nil)
	code := cc.c.refusedCode()
	if code == "" {
		r.revoke(cc)
		r.abort(c, "the hello was not refused: it carried no profile, or the pinned one (start the client with %s)", strings.Join(flags, " "))
	}
	if code != want {
		r.abort(c, "the hello was refused %s; want %s", code, want)
	}
	select {
	case <-cc.closed:
	case <-time.After(5 * time.Second):
	}
	refusedAt := time.Now()
	c.note("hello refused with error %s and closed", code)
	drain2(r.srv.attempts)
	if a, ok := r.s.waitAttempt(r.cfg.revokeWait); ok {
		c.fail("the client came back %.1f s after the refusal; a profile refusal is retried after 2.5-5 minutes (spec 2.6)",
			a.at.Sub(refusedAt).Seconds())
	} else {
		c.note("no new attempt for %s after the refusal", r.cfg.revokeWait)
	}
	if r.cfg.launcher == nil {
		fmt.Printf("Stop the client now: the next phase starts it with other flags.\n\n")
		time.Sleep(5 * time.Second)
	}
}

func drain2(ch chan attempt) {
	for {
		select {
		case <-ch:
		default:
			return
		}
	}
}

// ---------------------------------------------------------------------------------------------------------------
// Phase "records": C8, with the reliability test device.

func (r *compactRun) phaseRecords() {
	c := r.checks[8]
	r.s.startClient("--reliability", "--store", r.s.storeDir())
	rs := newRelSession(r.s)
	rc := rs.next(r.cfg.firstWait, "first", nil, nil)
	isCompact := rc.c.codecName() == codecCompact
	// Live records: no full_id, the time known; one event_ack range acks all three.
	rc.drained(c, 30*time.Second)
	rs.setAck("hold")
	m := rs.mark()
	rc.call(c, "emit_test", map[string]any{"event": "tick", "n": 3})
	time.Sleep(time.Second)
	var live []relRecord
	for _, rec := range rs.since(m) {
		if rec.first && rec.typ == "event" {
			live = append(live, rec)
		}
	}
	if len(live) != 3 {
		r.abort(c, "3 tick emitted, %d records arrived", len(live))
	}
	var ids []string
	for _, rec := range live {
		ids = append(ids, rec.id)
		if isCompact {
			fl := recFlags(rec.wire)
			if fl&1 != 0 {
				c.fail("live record %s sent with full_id (only records of another boot or generation need it)", rec.id)
			}
			if fl&(1<<4) != 0 {
				c.fail("live record %s sent with time unknown", rec.id)
			}
		} else if !rec.hasAge && !rec.hasTS {
			c.fail("live record %s without age_ms or ts", rec.id)
		}
	}
	if isCompact {
		ack, _ := json.Marshal(map[string]any{"v": protoV, "type": "event_ack", "ids": ids})
		if fr, err := edgecodec.NewSession().Encode(ack); err == nil && len(fr) == 1 && len(fr[0]) >= 4 {
			c.note("live records %v without full_id; acked by one event_ack with %d range(s)", ids, eventAckRanges(fr[0]))
		}
	} else {
		c.note("live records %v; acked by one event_ack", ids)
	}
	rc.ack(ids)
	rc.drained(c, 10*time.Second)
	// A refusal is final: the record is gone, not sent again.
	m = rs.mark()
	rc.call(c, "emit_test", map[string]any{"event": "tick", "n": 2})
	time.Sleep(time.Second)
	var two []string
	for _, rec := range rs.since(m) {
		if rec.first && rec.typ == "event" {
			two = append(two, rec.id)
		}
	}
	if len(two) != 2 {
		r.abort(c, "2 tick emitted, %d records arrived", len(two))
	}
	rc.mu.Lock()
	delete(rc.outstanding, two[0])
	delete(rc.outstanding, two[1])
	rc.mu.Unlock()
	_ = rc.c.send(map[string]any{"v": protoV, "type": "event_ack", "ids": []string{two[0]}, "refused": []map[string]string{{"id": two[1], "code": "invalid_payload"}}})
	if st := rc.drained(c, 10*time.Second); st.OutboxRAM == 0 {
		c.note("event_ack with %s acked and %s refused invalid_payload: outbox empty", two[0], two[1])
	}
	m2 := rs.mark()
	time.Sleep(2 * time.Second)
	for _, rec := range rs.since(m2) {
		if rec.id == two[1] {
			c.fail("the refused record %s was sent again", rec.id)
		}
	}
	// A restart with undelivered persistent records: they come back with full_id and the time unknown (or ts).
	m = rs.mark()
	rc.call(c, "emit_test", map[string]any{"event": "door", "n": 2})
	time.Sleep(time.Second)
	var doors []string
	for _, rec := range rs.since(m) {
		if rec.first && rec.typ == "event" && rec.event == "door" {
			doors = append(doors, rec.id)
		}
	}
	if len(doors) != 2 {
		r.abort(c, "2 door emitted, %d records arrived", len(doors))
	}
	oldBoot := rc.boot
	rc.call(c, "restart", nil)
	m = rs.mark()
	rc = rs.next(30*time.Second, "restart", nil, nil)
	time.Sleep(3 * time.Second)
	replayed := map[string]bool{}
	for _, rec := range rs.since(m) {
		if !contains(doors, rec.id) || rec.conn != rc.n {
			continue
		}
		replayed[rec.id] = true
		if isCompact {
			fl := recFlags(rec.wire)
			if fl&1 == 0 {
				c.fail("record %s of boot %d replayed in boot %d without full_id", rec.id, oldBoot, rc.boot)
			}
			if fl&(1<<2) != 0 {
				c.fail("record %s of an earlier boot replayed with age_ms (an uptime age does not survive a restart)", rec.id)
			}
			if fl&(1<<4) == 0 && fl&(1<<3) == 0 {
				c.fail("record %s of an earlier boot replayed without time unknown (or ts)", rec.id)
			}
		} else if rec.hasAge {
			c.fail("record %s of an earlier boot replayed with age_ms (want neither age_ms nor ts, or ts)", rec.id)
		}
	}
	if len(replayed) != len(doors) {
		c.fail("%d of %d unacked door records came back after the restart", len(replayed), len(doors))
	} else if !c.failed {
		if isCompact {
			c.note("after the restart %v came back with full_id and the time unknown", doors)
		} else {
			c.note("after the restart %v came back without age_ms", doors)
		}
	}
	rs.setAck("now")
	rc.ack(doors)
	rc.drained(c, 15*time.Second)
	if !c.failed {
		c.note("records of the earlier boot acked by an event_ack with their full prefix")
	}
	r.srv.mu.Lock()
	r.srv.revoked = true
	r.srv.mu.Unlock()
	_ = rc.c.send(map[string]any{"v": protoV, "type": "close", "reason": "revoked"})
	time.Sleep(200 * time.Millisecond)
	rc.c.closeRevoked()
}

// ---------------------------------------------------------------------------------------------------------------
// Report.

func (r *compactRun) report() int {
	fmt.Printf("\nEdge codec conformance results (%s codec)\n", r.codec)
	failed := 0
	for i := 1; i <= numCompactChecks; i++ {
		c := r.checks[i]
		res := "PASS"
		switch {
		case r.na[i]:
			res = "N/A"
		case !c.ran:
			res, failed = "NOT RUN", failed+1
		case c.failed:
			res, failed = "FAIL", failed+1
		}
		fmt.Printf("C%-2d %-7s %s\n", i, res, c.title)
		if r.na[i] {
			fmt.Printf("            compact codec only\n")
			continue
		}
		for _, n := range c.notes {
			fmt.Printf("            %s\n", n)
		}
	}
	applicable := 0
	for i := 1; i <= numCompactChecks; i++ {
		if !r.na[i] {
			applicable++
		}
	}
	if failed == 0 {
		fmt.Printf("\nAll %d codec checks that apply passed.\n", applicable)
	} else {
		fmt.Printf("\n%d of %d codec checks did not pass.\n", failed, applicable)
	}
	return failed
}

// ---------------------------------------------------------------------------------------------------------------
// Helpers: compact frame parts, CBOR keys, JSON equality.

// ackResult is the result bytes of a compact ack frame (spec 3.5.4), nil when it has none.
func ackResult(f []byte) []byte {
	if len(f) < 3+7 || f[0] != edgecodec.OpAck {
		return nil
	}
	b := f[3:]
	flags := b[6]
	off := 7
	if flags&32 != 0 {
		if off >= len(b) {
			return nil
		}
		off += 1 + int(b[off])
	}
	if flags&64 == 0 || off > len(b) {
		return nil
	}
	return b[off:]
}

// recFlags is the flags byte of a compact event, events_dropped or state frame.
func recFlags(f []byte) byte {
	if len(f) < 4 {
		return 0
	}
	return f[3]
}

// eventPayload is the payload bytes of a compact event frame (spec 3.5.6), nil when it has none.
func eventPayload(f []byte) []byte {
	if len(f) < 4 || f[0] != edgecodec.OpEvent {
		return nil
	}
	b := f[3:]
	flags := b[0]
	off := 1 + 4
	if flags&1 != 0 {
		off += 8
	}
	off += 2 // res, ev
	switch {
	case flags&(1<<3) != 0:
		off += 8
	case flags&(1<<2) != 0:
		off += 4
	}
	if flags&32 != 0 {
		if off >= len(b) {
			return nil
		}
		off += 1 + int(b[off])
	}
	if flags&64 == 0 || off > len(b) {
		return nil
	}
	return b[off:]
}

// eventAckRanges is n_ranges of a compact event_ack frame.
func eventAckRanges(f []byte) int {
	if len(f) < 4 {
		return -1
	}
	b := f[3:]
	off := 1
	if b[0]&1 != 0 {
		off += 8
	}
	if off >= len(b) {
		return -1
	}
	return int(b[off])
}

// cborKeyKinds counts the integer and text keys of the CBOR map b (definite lengths, spec 2.3).
func cborKeyKinds(b []byte) (ints, texts int, ok bool) {
	if len(b) == 0 || b[0]>>5 != 5 {
		return 0, 0, false
	}
	n, off, ok := cborArg(b, 0)
	if !ok {
		return 0, 0, false
	}
	for i := uint64(0); i < n; i++ {
		if off >= len(b) {
			return ints, texts, false
		}
		switch b[off] >> 5 {
		case 0, 1:
			ints++
		case 3:
			texts++
		}
		if off, ok = cborSkip(b, off); !ok {
			return ints, texts, false
		}
		if off, ok = cborSkip(b, off); !ok {
			return ints, texts, false
		}
	}
	return ints, texts, true
}

// cborArg reads the head at off: its argument and the offset after the head.
func cborArg(b []byte, off int) (uint64, int, bool) {
	if off >= len(b) {
		return 0, 0, false
	}
	info := b[off] & 31
	switch {
	case info < 24:
		return uint64(info), off + 1, true
	case info == 24 && off+2 <= len(b):
		return uint64(b[off+1]), off + 2, true
	case info == 25 && off+3 <= len(b):
		return uint64(binary.BigEndian.Uint16(b[off+1:])), off + 3, true
	case info == 26 && off+5 <= len(b):
		return uint64(binary.BigEndian.Uint32(b[off+1:])), off + 5, true
	case info == 27 && off+9 <= len(b):
		return binary.BigEndian.Uint64(b[off+1:]), off + 9, true
	}
	return 0, 0, false
}

// cborSkip returns the offset after the data item at off.
func cborSkip(b []byte, off int) (int, bool) {
	if off >= len(b) {
		return 0, false
	}
	major := b[off] >> 5
	arg, next, ok := cborArg(b, off)
	if !ok {
		return 0, false
	}
	switch major {
	case 0, 1, 7:
		return next, true
	case 2, 3:
		end := next + int(arg)
		return end, end <= len(b)
	case 4, 5:
		items := arg
		if major == 5 {
			items *= 2
		}
		for i := uint64(0); i < items; i++ {
			if next, ok = cborSkip(b, next); !ok {
				return 0, false
			}
		}
		return next, true
	}
	return 0, false // tags are not in the subset
}

// jsonEqual compares two JSON values: integers exactly, other numbers as float64, the rest structurally.
func jsonEqual(a, b json.RawMessage) bool {
	var x, y any
	if decodeNumbers(a, &x) != nil || decodeNumbers(b, &y) != nil {
		return false
	}
	return valuesEqual(x, y)
}

func decodeNumbers(raw json.RawMessage, v *any) error {
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.UseNumber()
	return dec.Decode(v)
}

func valuesEqual(x, y any) bool {
	switch a := x.(type) {
	case json.Number:
		b, ok := y.(json.Number)
		if !ok {
			return false
		}
		ia, oka := new(big.Int).SetString(string(a), 10)
		ib, okb := new(big.Int).SetString(string(b), 10)
		if oka && okb {
			return ia.Cmp(ib) == 0
		}
		fa, err1 := strconv.ParseFloat(string(a), 64)
		fb, err2 := strconv.ParseFloat(string(b), 64)
		return err1 == nil && err2 == nil && fa == fb
	case map[string]any:
		b, ok := y.(map[string]any)
		if !ok || len(a) != len(b) {
			return false
		}
		for k, v := range a {
			if w, ok := b[k]; !ok || !valuesEqual(v, w) {
				return false
			}
		}
		return true
	case []any:
		b, ok := y.([]any)
		if !ok || len(a) != len(b) {
			return false
		}
		for i := range a {
			if !valuesEqual(a[i], b[i]) {
				return false
			}
		}
		return true
	default:
		return x == y
	}
}

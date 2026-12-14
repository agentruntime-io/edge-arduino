package main

// The codec layer at the server's socket (compact protocol spec sections 3-5). Every connection starts undecided; its
// first frame picks the codec: a binary message whose first byte is 0x01 (compact hello) makes it compact, a text
// message JSON v2. From then on every frame both ways uses that codec. Compact frames are decoded to v2 JSON on read
// and the server's JSON frames are encoded on write, through agentruntime-mcp-go relay/edgecodec (the relay's own
// codec), so every check works on JSON frames and runs unchanged in both codecs.
//
// The layer also does what the relay does around the codec:
//   - the hello's profile is resolved (profiles.go) or its capability document numbered (edgecodec.DynamicTable);
//   - the heartbeat: the server never pings; it answers a device ping with pong, applies the hello's heartbeat_s in
//     every welcome, and drops a WebSocket silent for 2H + 30 s;
//   - welcome, recheck and journal_ack frames are split to fit the device's max_rx (and at most 32 recheck items a
//     frame, the v2 batch);
//   - an answer that names only a seq (a compact device's late ack on a new connection) gets its command id back from
//     the seqs this server sent, as control resolves it through the attempts table.
//
// Refusals, as the spec says (the relay differs where noted in PORTING.md): a frame of the other codec mid-session,
// a bad length or an extended length on a non-MCP frame is invalid_frame and a close (protocol_error); an unknown
// opcode is unknown_type and the connection stays open; another undecodable compact frame is invalid_frame, open.

import (
	"bytes"
	"encoding/json"
	"fmt"
	"sync"
	"time"

	"github.com/agentruntime-io/agentruntime-mcp-go/relay/edgecodec"
	"github.com/gorilla/websocket"
)

const (
	codecJSON    = "json"
	codecCompact = "compact"

	// recheckBatch is the most recheck items in one frame (protocol v2: control's batches of 32).
	recheckBatch = 32
)

// heartbeatSlack is the 30 s of the relay's 2H + 30 s silence rule and the device's H + 30 s (a variable for tests).
var heartbeatSlack = 30 * time.Second

type inFrame struct {
	at    time.Time
	raw   []byte // the message as it arrived (a compact frame, or JSON text)
	typ   string
	codec string
	m     map[string]json.RawMessage // the frame as v2 JSON (decoded from compact)
	perr  error
}

type pingSeen struct {
	at      time.Time
	silence time.Duration // since the server's last frame
	pong    bool          // answered
}

type conn struct {
	ws     *websocket.Conn
	wmu    sync.Mutex // socket writes
	smu    sync.Mutex // one logical send (a welcome and the frames it was split into) at a time
	frames chan inFrame
	srv    *server
	// MQTT connections (mqtt.go) have no ws: they send and drop through these.
	sendFn func([]byte) error
	killFn func()

	doneOnce sync.Once
	done     chan struct{} // closed when the connection's read side ended

	mu         sync.Mutex
	codec      string // "", codecJSON, codecCompact
	cs         *edgecodec.Session
	firstText  bool
	firstByte  byte
	firstAt    time.Time
	sentBefore int             // frames the server sent before the first frame arrived (must be 0)
	maxRx      int             // hello.max_rx, 0 = not given
	askedHB    int64           // hello.heartbeat_s
	heartbeat  time.Duration   // applied (welcome.heartbeat_s), 0 before the first hello
	profile    *profileDef     // the hello's profile, nil for a dynamic hello
	caps       json.RawMessage // the session's capability document: the hello's, or the profile's expanded
	refused    string          // the code the server refused the hello with (it then closed)
	closedBy   string          // why the server closed or dropped the connection ("" = it did not)
	otherCodec int             // frames of the other codec received mid-session
	badFrames  []string        // compact frames that did not decode
	lastSent   time.Time
	lastRecv   time.Time
	maxQuiet   time.Duration // longest time without a server frame while the watchdog ran
	pings      []pingSeen
	noPong     bool // C9: leave pings unanswered
	mute       bool // C9: send nothing but pongs
	watchdog   bool
	maxBody    int            // largest frame body sent (compact: after the header; JSON: the text)
	sentFrames map[string]int // frames sent by type (after splitting)
}

func newConn(srv *server, ws *websocket.Conn) *conn {
	return &conn{ws: ws, srv: srv, frames: make(chan inFrame, 256), done: make(chan struct{}), sentFrames: map[string]int{}}
}

func (c *conn) finish() { c.doneOnce.Do(func() { close(c.done) }) }

func (c *conn) codecName() string {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.codec
}

// capabilities is the session's capability document: the hello's, or its profile's expanded.
func (c *conn) capabilities(hello map[string]json.RawMessage) json.RawMessage {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.caps != nil {
		return c.caps
	}
	return hello["capabilities"]
}

func (c *conn) refusedCode() string {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.refused
}

func (c *conn) readLoop() {
	defer c.finish()
	defer close(c.frames)
	c.ws.SetReadLimit(1 << 20) // larger than the protocol limit, so oversize frames are seen and reported
	for {
		mt, data, err := c.ws.ReadMessage()
		if err != nil {
			return
		}
		c.deliver(data, mt == websocket.TextMessage, time.Now())
	}
}

// deliver runs one received message through the codec layer and hands the frame to the checks. text: a WebSocket
// text message; over MQTT a payload that starts with '{'.
func (c *conn) deliver(data []byte, text bool, at time.Time) {
	c.mu.Lock()
	c.lastRecv = at
	if c.codec == "" {
		c.firstText, c.firstAt = text, at
		if len(data) > 0 {
			c.firstByte = data[0]
		}
		switch {
		case !text && edgecodec.Opcode(data) == edgecodec.OpHello:
			c.codec, c.cs = codecCompact, edgecodec.NewSession()
		case text:
			c.codec = codecJSON
		default:
			c.mu.Unlock()
			// Neither a JSON text frame nor a compact hello (spec 4): invalid_frame, close protocol_error.
			_ = c.send(errFrame("invalid_frame", "the first frame must be a JSON hello or a compact hello (0x01)", ""))
			c.closeWith("protocol_error")
			return
		}
	}
	codec, cs := c.codec, c.cs
	c.mu.Unlock()

	f := inFrame{at: at, raw: data, codec: codec}
	switch codec {
	case codecCompact:
		if text {
			c.refuseOther("this connection uses the compact codec: binary frames only")
			return
		}
		js, ok := c.decodeCompact(cs, data)
		if !ok {
			return
		}
		f.perr = json.Unmarshal(js, &f.m)
	default:
		if !text {
			c.refuseOther("this connection uses JSON: text frames only")
			return
		}
		f.perr = json.Unmarshal(data, &f.m)
	}
	if f.perr == nil {
		_ = json.Unmarshal(f.m["type"], &f.typ)
	}
	switch f.typ {
	case "ping":
		c.onPing(f)
		return
	case "pong":
		return // the server sends no pings; a pong is harmless
	case "hello":
		if !c.onHello(f) {
			return
		}
	case "ack", "outcome", "stage", "error":
		c.resolveSeq(f.m)
	}
	c.frames <- f
}

// decodeCompact splits and decodes one compact frame; refusals are answered here.
func (c *conn) decodeCompact(cs *edgecodec.Session, data []byte) ([]byte, bool) {
	op, _, err := edgecodec.Split(data)
	if err != nil {
		// A bad length, or an extended length on a non-MCP frame (spec 3.1): invalid_frame, close.
		c.noteBad(fmt.Sprintf("%v", err))
		_ = c.send(errFrame("invalid_frame", err.Error(), ""))
		c.closeWith("protocol_error")
		return nil, false
	}
	if !knownOpcode(op) || op == edgecodec.OpAuth {
		// An unknown opcode, or auth (raw TLS only, spec 11): unknown_type, ignored, the connection stays.
		c.noteBad(fmt.Sprintf("opcode 0x%02x", op))
		_ = c.send(errFrame("unknown_type", fmt.Sprintf("unknown opcode 0x%02x", op), ""))
		return nil, false
	}
	js, err := cs.Decode(data)
	if err != nil {
		c.noteBad(err.Error())
		_ = c.send(errFrame("invalid_frame", err.Error(), ""))
		if op == edgecodec.OpHello {
			c.closeWith("protocol_error")
		}
		return nil, false
	}
	return js, true
}

func (c *conn) noteBad(s string) {
	c.mu.Lock()
	c.badFrames = append(c.badFrames, s)
	c.mu.Unlock()
}

func (c *conn) refuseOther(msg string) {
	c.mu.Lock()
	c.otherCodec++
	c.mu.Unlock()
	_ = c.send(errFrame("invalid_frame", msg, ""))
	c.closeWith("protocol_error")
}

var opcodeSet = func() map[byte]bool {
	out := map[byte]bool{}
	ops, _ := edgecodec.CodesJSON()["opcodes"].(map[string]string)
	for _, h := range ops {
		var b byte
		if _, err := fmt.Sscanf(h, "0x%02x", &b); err == nil {
			out[b] = true
		}
	}
	return out
}()

func knownOpcode(op byte) bool { return opcodeSet[op] }

// onHello resolves the hello's profile or numbers its document, and notes heartbeat_s and max_rx. false: the hello
// was refused (and the connection closed).
func (c *conn) onHello(f inFrame) bool {
	if f.perr != nil {
		return true // the checks report it
	}
	id := str(f.m["id"])
	var prof *profileDef
	caps := f.m["capabilities"]
	if !absent(f.m["profile"]) {
		p, code, msg := resolveProfile(f.m["profile"])
		if code != "" {
			c.mu.Lock()
			c.refused = code
			c.mu.Unlock()
			_ = c.send(errFrame(code, msg, id))
			c.closeWith(code)
			return false
		}
		prof, caps = p, p.doc
	}
	var table *edgecodec.Table
	if prof != nil {
		table = prof.table
	} else if !absent(caps) {
		table, _ = edgecodec.DynamicTable(caps) // a bad document is reported by the checks
	}
	var hb, rx int64
	_ = json.Unmarshal(f.m["heartbeat_s"], &hb)
	_ = json.Unmarshal(f.m["max_rx"], &rx)
	c.mu.Lock()
	c.profile = prof
	c.caps = nil
	if prof != nil {
		c.caps = prof.doc
	}
	c.askedHB, c.maxRx = hb, int(rx)
	c.heartbeat = c.srv.applyHeartbeat(hb)
	if c.cs != nil && table != nil {
		c.cs.SetTable(table)
	}
	c.mu.Unlock()
	return true
}

// resolveSeq gives an answer that names only a seq its command id from the seqs this server sent (spec 3.2).
func (c *conn) resolveSeq(m map[string]json.RawMessage) {
	if m == nil || str(m["id"]) != "" {
		return
	}
	var seq int64
	if json.Unmarshal(m["seq"], &seq) != nil || seq <= 0 {
		return
	}
	if id := c.srv.seqID(seq); id != "" {
		m["id"], _ = json.Marshal(id)
	}
}

func (c *conn) onPing(f inFrame) {
	c.mu.Lock()
	p := pingSeen{at: f.at, silence: f.at.Sub(c.lastSent), pong: !c.noPong}
	if c.lastSent.IsZero() {
		p.silence = 0
	}
	c.pings = append(c.pings, p)
	c.mu.Unlock()
	if !p.pong {
		return
	}
	pong := map[string]any{"v": protoV, "type": "pong"}
	if id := str(f.m["id"]); id != "" {
		pong["id"] = id // JSON: echoed
	}
	_ = c.sendFrame(pong, true)
}

// send writes one server frame (v2 JSON) in the connection's codec.
func (c *conn) send(v any) error { return c.sendFrame(v, false) }

func (c *conn) sendFrame(v any, isPong bool) error {
	b, err := json.Marshal(v)
	if err != nil {
		return err
	}
	var m map[string]json.RawMessage
	if err := json.Unmarshal(b, &m); err != nil {
		return err
	}
	typ := str(m["type"])
	c.smu.Lock()
	defer c.smu.Unlock()
	c.mu.Lock()
	if c.codec == "" {
		c.sentBefore++
	}
	if c.mute && !isPong {
		c.mu.Unlock()
		return nil
	}
	if typ == "welcome" {
		var hb int64
		if json.Unmarshal(m["heartbeat_s"], &hb) == nil && hb > 0 {
			c.heartbeat = time.Duration(hb) * time.Second
		} else if c.heartbeat > 0 {
			m["heartbeat_s"], _ = json.Marshal(int64(c.heartbeat / time.Second))
		}
		if !c.watchdog && c.ws != nil && c.heartbeat > 0 {
			c.watchdog = true
			go c.watch()
		}
	}
	maxRx := c.maxRx
	c.mu.Unlock()
	c.noteSeqs(typ, m)
	frames := []map[string]json.RawMessage{m}
	if maxRx > 0 && (typ == "welcome" || typ == "recheck" || typ == "journal_ack") {
		frames = c.split(m, typ, maxRx)
	}
	for _, f := range frames {
		js, _ := json.Marshal(f)
		if err := c.writeJSON(js, str(f["type"])); err != nil {
			return err
		}
	}
	return nil
}

// noteSeqs records which command id each seq of a command or recheck item names.
func (c *conn) noteSeqs(typ string, m map[string]json.RawMessage) {
	type item struct {
		ID  string `json:"id"`
		Seq int64  `json:"seq"`
	}
	var items []item
	switch typ {
	case "command":
		var it item
		_ = json.Unmarshal(mustJSON(m), &it)
		items = append(items, it)
	case "welcome":
		_ = json.Unmarshal(m["recheck"], &items)
	case "recheck":
		_ = json.Unmarshal(m["items"], &items)
	}
	for _, it := range items {
		if it.ID != "" && it.Seq > 0 {
			c.srv.noteSeq(it.Seq, it.ID)
		}
	}
}

// writeJSON encodes one JSON frame in the session's codec and writes it.
func (c *conn) writeJSON(js []byte, typ string) error {
	c.mu.Lock()
	codec, cs := c.codec, c.cs
	c.mu.Unlock()
	if codec != codecCompact {
		return c.write(js, true, typ, len(js))
	}
	frames, err := cs.Encode(js)
	if err != nil {
		return fmt.Errorf("compact encode of %s: %w", typ, err)
	}
	for _, f := range frames {
		if err := c.write(f, false, typ, len(f)-headerLen(f)); err != nil {
			return err
		}
	}
	return nil
}

func headerLen(f []byte) int {
	if len(f) >= 3 && f[1] == 0xFF && f[2] == 0xFF {
		return 7
	}
	return 3
}

// write puts one message on the socket (or MQTT topic) and accounts for it.
func (c *conn) write(b []byte, text bool, typ string, body int) error {
	c.mu.Lock()
	c.lastSent = time.Now()
	c.sentFrames[typ]++
	if body > c.maxBody {
		c.maxBody = body
	}
	c.mu.Unlock()
	if c.sendFn != nil {
		return c.sendFn(b)
	}
	mt := websocket.BinaryMessage
	if text {
		mt = websocket.TextMessage
	}
	c.wmu.Lock()
	defer c.wmu.Unlock()
	return c.ws.WriteMessage(mt, b)
}

// sendRaw writes bytes as they are (the -compact checks' broken frames, a frame of the other codec).
func (c *conn) sendRaw(b []byte, text bool) error { return c.write(b, text, "raw", len(b)) }

// encodedSize is the body size of a JSON frame in the session's codec.
func (c *conn) encodedSize(js []byte) int {
	c.mu.Lock()
	codec, cs := c.codec, c.cs
	c.mu.Unlock()
	if codec != codecCompact {
		return len(js)
	}
	frames, err := cs.Encode(js)
	if err != nil {
		return 1 << 30
	}
	n := 0
	for _, f := range frames {
		if s := len(f) - headerLen(f); s > n {
			n = s
		}
	}
	return n
}

// split cuts a welcome, recheck or journal_ack frame into frames that fit maxRx (spec 3.5.2): the welcome keeps as
// many recheck items and journal acks as fit, recheck frames carry the rest (more: true but on the last), and
// journal_ack frames the remaining seqs. Nothing is dropped.
func (c *conn) split(m map[string]json.RawMessage, typ string, maxRx int) []map[string]json.RawMessage {
	clone := func(src map[string]json.RawMessage) map[string]json.RawMessage {
		out := make(map[string]json.RawMessage, len(src))
		for k, v := range src {
			out[k] = v
		}
		return out
	}
	size := func(f map[string]json.RawMessage) int { return c.encodedSize(mustJSON(f)) }
	var items, seqs []json.RawMessage
	var more bool
	switch typ {
	case "welcome":
		_ = json.Unmarshal(m["recheck"], &items)
		_ = json.Unmarshal(m["journal_ack"], &seqs)
		_ = json.Unmarshal(m["recheck_more"], &more)
	case "recheck":
		_ = json.Unmarshal(m["items"], &items)
		_ = json.Unmarshal(m["more"], &more)
	case "journal_ack":
		_ = json.Unmarshal(m["seqs"], &seqs)
	}
	if size(m) <= maxRx && len(items) <= recheckBatch {
		return []map[string]json.RawMessage{m}
	}
	setList := func(f map[string]json.RawMessage, key string, list []json.RawMessage) {
		if len(list) == 0 {
			delete(f, key)
			return
		}
		f[key], _ = json.Marshal(list)
	}
	// fill puts as many entries of *list into f[key] as fit, at most max; at least one, even when that one does not
	// fit (a frame must make progress).
	fill := func(f map[string]json.RawMessage, key string, list *[]json.RawMessage, max int) {
		n := 0
		for n < len(*list) && n < max {
			setList(f, key, (*list)[:n+1])
			if n > 0 && size(f) > maxRx {
				break
			}
			n++
		}
		setList(f, key, (*list)[:n])
		*list = (*list)[n:]
	}
	var out []map[string]json.RawMessage
	first := clone(m)
	switch typ {
	case "welcome":
		delete(first, "recheck")
		delete(first, "journal_ack")
		delete(first, "recheck_more")
		fill(first, "recheck", &items, recheckBatch)
		if len(items) > 0 || more {
			first["recheck_more"] = json.RawMessage("true")
			if size(first) > maxRx {
				// the flag itself may tip it over: give back one item
				last := []json.RawMessage{}
				_ = json.Unmarshal(first["recheck"], &last)
				if len(last) > 1 {
					items = append([]json.RawMessage{last[len(last)-1]}, items...)
					setList(first, "recheck", last[:len(last)-1])
				}
			}
		}
		fill(first, "journal_ack", &seqs, 255)
		out = append(out, first)
	}
	for len(items) > 0 {
		f := map[string]json.RawMessage{"v": json.RawMessage("2"), "type": json.RawMessage(`"recheck"`), "more": json.RawMessage("true")}
		fill(f, "items", &items, recheckBatch)
		if len(items) == 0 && !more {
			f["more"] = json.RawMessage("false")
		}
		out = append(out, f)
	}
	for len(seqs) > 0 {
		f := map[string]json.RawMessage{"v": json.RawMessage("2"), "type": json.RawMessage(`"journal_ack"`)}
		fill(f, "seqs", &seqs, 255)
		out = append(out, f)
	}
	return out
}

// watch drops a WebSocket that stays silent for 2H + 30 s (spec 5), and measures the longest server silence.
func (c *conn) watch() {
	t := time.NewTicker(100 * time.Millisecond)
	defer t.Stop()
	for {
		select {
		case <-c.done:
			return
		case now := <-t.C:
			c.mu.Lock()
			if q := now.Sub(c.lastSent); q > c.maxQuiet {
				c.maxQuiet = q
			}
			limit := 2*c.heartbeat + heartbeatSlack
			silent := now.Sub(c.lastRecv)
			c.mu.Unlock()
			if silent > limit {
				c.mu.Lock()
				c.closedBy = "heartbeat_timeout"
				c.mu.Unlock()
				c.srv.logf("dropped the connection: nothing received for %.1f s (2 x heartbeat %s + %s)", silent.Seconds(),
					c.heartbeat, heartbeatSlack)
				c.kill()
				return
			}
		}
	}
}

// kill drops the TCP connection without a close frame, like a crashed or redeployed server.
func (c *conn) kill() {
	if c.killFn != nil {
		c.killFn()
		return
	}
	_ = c.ws.UnderlyingConn().Close()
}

// closeWith ends the connection with a WebSocket close 1000 carrying reason (MQTT: drops the client).
func (c *conn) closeWith(reason string) {
	c.mu.Lock()
	if c.closedBy == "" {
		c.closedBy = reason
	}
	c.mu.Unlock()
	if c.ws == nil {
		c.kill()
		return
	}
	c.wmu.Lock()
	_ = c.ws.WriteControl(websocket.CloseMessage, websocket.FormatCloseMessage(websocket.CloseNormalClosure, reason), time.Now().Add(time.Second))
	c.wmu.Unlock()
	_ = c.ws.Close()
}

// closeRevoked ends the connection after the close frame: a WebSocket close 1000 "revoked", or (MQTT) dropping the
// client.
func (c *conn) closeRevoked() { c.closeWith("revoked") }

// setMute and setNoPong are the C9 controls: send nothing but pongs; leave pings unanswered.
func (c *conn) setMute(v bool) {
	c.mu.Lock()
	c.mute = v
	c.mu.Unlock()
}

func (c *conn) setNoPong(v bool) {
	c.mu.Lock()
	c.noPong = v
	c.mu.Unlock()
}

func (c *conn) pingLog() []pingSeen {
	c.mu.Lock()
	defer c.mu.Unlock()
	return append([]pingSeen(nil), c.pings...)
}

// textFirst reports whether s starts like a JSON object (an MQTT payload carries no message type).
func textFirst(b []byte) bool {
	t := bytes.TrimLeft(b, " \t\r\n")
	return len(t) > 0 && t[0] == '{'
}

// waitCodec waits until the first frame picked the codec (or d passes, or the connection ends).
func (c *conn) waitCodec(d time.Duration) string {
	deadline := time.Now().Add(d)
	for time.Now().Before(deadline) {
		if name := c.codecName(); name != "" {
			return name
		}
		select {
		case <-c.done:
			return c.codecName()
		case <-time.After(20 * time.Millisecond):
		}
	}
	return c.codecName()
}

func (c *conn) appliedHeartbeat() time.Duration {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.heartbeat
}

func (c *conn) quietMax() time.Duration {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.maxQuiet
}

// judgeHeartbeat (check 3) reads the device pings of a connection between from and to: one after every H without a
// server frame (not much earlier, and never a silence much longer than H without one), each answered with pong.
func judgeHeartbeat(c *check, cn *conn, from, to time.Time) {
	h := cn.appliedHeartbeat()
	if h <= 0 {
		c.fail("no heartbeat was applied (no welcome)")
		return
	}
	var pings []pingSeen
	for _, p := range cn.pingLog() {
		if !p.at.Before(from) && !p.at.After(to) {
			pings = append(pings, p)
		}
	}
	dur := to.Sub(from)
	quiet := cn.quietMax()
	if len(pings) == 0 {
		if dur < h+5*time.Second {
			c.note("the soak (%s) is shorter than the heartbeat (%s): no ping was due", dur.Round(time.Second), h)
		} else {
			c.fail("no ping in %s with heartbeat_s %d: the device must ping when it has received nothing for that long (the server no longer pings)",
				dur.Round(time.Second), int(h/time.Second))
		}
		return
	}
	lo, hi := pings[0].silence, pings[0].silence
	for _, p := range pings {
		lo, hi = min(lo, p.silence), max(hi, p.silence)
		if p.silence < h/2 {
			c.fail("a ping came after %.1f s without a server frame; heartbeat_s is %d (ping only after that long)", p.silence.Seconds(), int(h/time.Second))
		}
	}
	if quiet > h+10*time.Second {
		c.fail("the server sent nothing for %.1f s and no ping came (heartbeat_s %d: ping after that long without a frame)", quiet.Seconds(), int(h/time.Second))
	}
	if !c.failed {
		c.note("%d pings, each after %.1f-%.1f s without a server frame (heartbeat %d s), every one answered with pong",
			len(pings), lo.Seconds(), hi.Seconds(), int(h/time.Second))
	}
}

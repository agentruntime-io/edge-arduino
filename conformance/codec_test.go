package main

import (
	"bytes"
	"encoding/hex"
	"encoding/json"
	"flag"
	"net"
	"os"
	"path/filepath"
	"reflect"
	"strconv"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/agentruntime-io/agentruntime-mcp-go/relay/edgecodec"
	"github.com/gorilla/websocket"
)

var updateVectors = flag.Bool("update-vectors", false, "rewrite test/vectors/compact_codes.json from edgecodec.CodesJSON()")

func TestMain(m *testing.M) {
	heartbeatSlack = 3 * time.Second // the device's H + slack and the server's 2H + slack, shortened for the tests
	os.Exit(m.Run())
}

// simLauncher is the tests' client runner: it starts a simulated device with the flags a pass asks for.
type simLauncher struct {
	t    *testing.T
	addr string
	key  string
	mu   sync.Mutex
	dev  *simDevice
	runs []string
}

func (l *simLauncher) describe(args []string) string { return "sim " + strings.Join(args, " ") }
func (l *simLauncher) track(string)                  {}

func (l *simLauncher) start(args []string) {
	l.stop()
	o := simOpts{codec: codecJSON}
	for i := 0; i < len(args); i++ {
		next := func() string {
			if i+1 < len(args) {
				i++
				return args[i]
			}
			return ""
		}
		switch args[i] {
		case "--codec":
			o.codec = next()
		case "--profile":
			o.profile, _ = strconv.ParseInt(next(), 10, 64)
		case "--profile-hash":
			o.profileHash = next()
		case "--compact-checks":
			o.compactChecks = true
		case "--max-rx":
			o.maxRx, _ = strconv.Atoi(next())
		case "--store":
			next()
		case "--reliability":
			o.rel = true
		}
	}
	d := newSimDevice(l.t, l.addr, l.key, o)
	l.mu.Lock()
	l.dev = d
	l.runs = append(l.runs, strings.Join(args, " "))
	l.mu.Unlock()
	go d.run()
}

func (l *simLauncher) stop() {
	l.mu.Lock()
	d := l.dev
	l.dev = nil
	l.mu.Unlock()
	if d != nil {
		d.stop()
	}
}

func listen(t *testing.T) net.Listener {
	t.Helper()
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	return ln
}

func failures(checks []*check) []string {
	var out []string
	for i, c := range checks {
		if c == nil {
			continue
		}
		if !c.ran || c.failed {
			out = append(out, strconv.Itoa(i)+" "+c.title+": "+strings.Join(c.notes, " | "))
		}
	}
	return out
}

// The base checklist passes in both codecs against the simulated device: every check runs unchanged in compact.
func TestChecklistBothCodecs(t *testing.T) {
	for _, codec := range []string{codecJSON, codecCompact} {
		t.Run(codec, func(t *testing.T) {
			t.Parallel()
			ln := listen(t)
			cfg := simConfig(ln.Addr().String())
			cfg.codec, cfg.codecFlag = codec, true
			l := &simLauncher{t: t, addr: ln.Addr().String(), key: cfg.key}
			cfg.launcher = l
			s := newSession(cfg)
			code := s.execute(ln)
			l.stop()
			if code != 0 {
				t.Fatalf("checklist failed in %s: %v", codec, failures(s.checks[:]))
			}
			if s.soakConn == nil || s.soakConn.codecName() != codec {
				t.Fatalf("the soak connection did not use %s", codec)
			}
			if p := s.soakConn.pingLog(); len(p) == 0 {
				t.Fatal("no device ping during the soak")
			}
		})
	}
}

// The codec checks pass against the simulated device in both codecs (C8 with the part of the reliability device the
// simulation has: count, status, emit_test and restart).
func TestCompactChecksSim(t *testing.T) {
	for _, codec := range []string{codecJSON, codecCompact} {
		t.Run(codec, func(t *testing.T) {
			t.Parallel()
			ln := listen(t)
			cfg := simConfig(ln.Addr().String())
			cfg.codec, cfg.codecFlag, cfg.compact = codec, true, true
			cfg.firstWait = 5 * time.Second
			l := &simLauncher{t: t, addr: ln.Addr().String(), key: cfg.key}
			cfg.launcher = l
			s := newSession(cfg)
			stop := s.serve(ln)
			defer stop()
			r := newCompactRun(s)
			r.runAll()
			var bad []string
			for i := 1; i <= numCompactChecks; i++ {
				c := r.checks[i]
				if r.na[i] {
					continue
				}
				if !c.ran || c.failed {
					bad = append(bad, c.title+": "+strings.Join(c.notes, " | "))
				}
			}
			if len(bad) > 0 {
				t.Fatalf("%s: %v", codec, bad)
			}
			if r.report() != 0 {
				t.Fatal("the report counts failures")
			}
			for i := 1; i <= numCompactChecks; i++ {
				t.Logf("%s %v", r.checks[i].title, r.checks[i].notes)
			}
		})
	}
}

// ---------------------------------------------------------------------------------------------------------------
// The codec layer, driven by hand over a WebSocket.

type rawDevice struct {
	t  *testing.T
	ws *websocket.Conn
	cs *edgecodec.Session
}

// dialRaw connects to a server that accepts every connection with the key and hands each conn to got.
func dialRaw(t *testing.T, cfg config) (*server, *rawDevice) {
	t.Helper()
	ln := listen(t)
	s := newSession(cfg)
	stop := s.serve(ln)
	t.Cleanup(stop)
	go func() {
		for c := range s.srv.conns {
			go func(c *conn) {
				for range c.frames {
				}
			}(c)
		}
	}()
	ws, _, err := websocket.DefaultDialer.Dial("ws://"+ln.Addr().String()+cfg.path, map[string][]string{"Authorization": {"Bearer " + cfg.key}})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = ws.Close() })
	return s.srv, &rawDevice{t: t, ws: ws, cs: edgecodec.NewSession()}
}

func (d *rawDevice) sendJSON(js string) {
	d.t.Helper()
	frames, err := d.cs.Encode([]byte(js))
	if err != nil {
		d.t.Fatalf("encode %s: %v", js, err)
	}
	for _, f := range frames {
		if err := d.ws.WriteMessage(websocket.BinaryMessage, f); err != nil {
			d.t.Fatal(err)
		}
	}
}

// read returns the next frame as JSON (decoded when binary) and whether the connection is still open.
func (d *rawDevice) read(timeout time.Duration) (map[string]any, []byte, bool) {
	_ = d.ws.SetReadDeadline(time.Now().Add(timeout))
	mt, data, err := d.ws.ReadMessage()
	if err != nil {
		return nil, nil, false
	}
	js := data
	if mt == websocket.BinaryMessage {
		if js, err = d.cs.Decode(data); err != nil {
			d.t.Fatalf("decode %x: %v", data, err)
		}
	}
	var m map[string]any
	_ = json.Unmarshal(js, &m)
	return m, data, true
}

func compactHello(caps string, extra string) string {
	return `{"v":2,"type":"hello","fw":"raw-1","heartbeat_s":0,"max_rx":0` + extra +
		`,"device":{"lib":"raw/1","features":[],"boot":7,"generation":0},"capabilities":` + caps + `}`
}

func testCfg() config {
	c := simConfig("")
	c.codec = ""
	return c
}

func TestCodecFirstFrameAndOtherCodecRefused(t *testing.T) {
	srv, d := dialRaw(t, testCfg())
	_ = srv
	d.sendJSON(compactHello(simBaseDoc, ""))
	// The server answers only what the checks send; here none run, so send a JSON text frame: refused and closed.
	if err := d.ws.WriteMessage(websocket.TextMessage, []byte(`{"v":2,"type":"ping"}`)); err != nil {
		t.Fatal(err)
	}
	m, raw, ok := d.read(2 * time.Second)
	if !ok || m["type"] != "error" || m["code"] != "invalid_frame" || raw[0] != edgecodec.OpError {
		t.Fatalf("want a compact error invalid_frame, got %v %x", m, raw)
	}
	if _, _, ok := d.read(2 * time.Second); ok {
		t.Fatal("the connection stayed open after a frame of the other codec")
	}
}

func TestCodecBadLengthsCloseUnknownOpcodeStays(t *testing.T) {
	for name, frame := range map[string][]byte{
		"bad length":        {edgecodec.OpPing, 0x00, 0x05},
		"extended non-MCP":  {edgecodec.OpPing, 0xFF, 0xFF, 0, 0, 0, 0},
		"unknown opcode":    {0xF3, 0x00, 0x00},
		"auth on WebSocket": {edgecodec.OpAuth, 0x00, 0x01, 0x00},
	} {
		t.Run(name, func(t *testing.T) {
			_, d := dialRaw(t, testCfg())
			d.sendJSON(compactHello(simBaseDoc, ""))
			_ = d.ws.WriteMessage(websocket.BinaryMessage, frame)
			m, _, ok := d.read(2 * time.Second)
			stays := strings.Contains(name, "opcode") || strings.Contains(name, "auth")
			want := "invalid_frame"
			if stays {
				want = "unknown_type"
			}
			if !ok || m["code"] != want {
				t.Fatalf("want error %s, got %v", want, m)
			}
			if !stays {
				if _, _, ok := d.read(time.Second); ok {
					t.Fatal("the connection stayed open")
				}
				return
			}
			d.sendJSON(`{"v":2,"type":"ping"}`) // still open: a ping is answered
			if m, _, ok = d.read(time.Second); !ok || m["type"] != "pong" {
				t.Fatalf("the connection did not stay open: %v %v", ok, m)
			}
		})
	}
}

func TestPingAnsweredBothCodecs(t *testing.T) {
	_, d := dialRaw(t, testCfg())
	d.sendJSON(compactHello(simBaseDoc, ""))
	d.sendJSON(`{"v":2,"type":"ping"}`)
	m, raw, ok := d.read(time.Second)
	if !ok || m["type"] != "pong" || !bytes.Equal(raw, []byte{edgecodec.OpPong, 0, 0}) {
		t.Fatalf("compact ping: got %v %x", m, raw)
	}
	_, j := dialRaw(t, testCfg())
	_ = j.ws.WriteMessage(websocket.TextMessage, []byte(strings.Replace(compactHello(simBaseDoc, ""), `"type":"hello"`, `"type":"hello"`, 1)))
	_ = j.ws.WriteMessage(websocket.TextMessage, []byte(`{"v":2,"type":"ping","id":"p7"}`))
	_ = j.ws.SetReadDeadline(time.Now().Add(time.Second))
	_, data, err := j.ws.ReadMessage()
	if err != nil || !strings.Contains(string(data), `"type":"pong"`) || !strings.Contains(string(data), `"id":"p7"`) {
		t.Fatalf("JSON ping: got %s %v", data, err)
	}
}

func TestProfileHelloRefusalsAndNumbering(t *testing.T) {
	hello := func(num int, hash string) string {
		return `{"v":2,"type":"hello","fw":"raw-1","heartbeat_s":60,"max_rx":512,"device":{"lib":"raw/1","features":[],"boot":7,"generation":0},` +
			`"profile":{"number":` + strconv.Itoa(num) + `,"version":1,"hash":"` + hash + `"}}`
	}
	for _, tc := range []struct {
		num  int
		hash string
		want string
	}{{901, "0000000000000000", "profile_mismatch"}, {999, "0000000000000000", "unknown_profile"}, {902, "1111111111111111", "profile_mismatch"}} {
		_, d := dialRaw(t, testCfg())
		d.sendJSON(hello(tc.num, tc.hash))
		m, _, ok := d.read(2 * time.Second)
		if !ok || m["code"] != tc.want {
			t.Fatalf("profile %d hash %s: want %s, got %v", tc.num, tc.hash, tc.want, m)
		}
		if _, _, ok := d.read(time.Second); ok {
			t.Fatalf("profile %d: the connection stayed open after %s", tc.num, tc.want)
		}
	}
	// The pinned hash is accepted; the conn numbers with the profile (typed, fixed set_relay args).
	ln := listen(t)
	s := newSession(testCfg())
	stop := s.serve(ln)
	defer stop()
	ws, _, err := websocket.DefaultDialer.Dial("ws://"+ln.Addr().String()+"/v1/edge/connect", map[string][]string{"Authorization": {"Bearer " + s.cfg.key}})
	if err != nil {
		t.Fatal(err)
	}
	defer ws.Close()
	dev := edgecodec.NewSession()
	dev.SetTable(builtinProfiles[901].table)
	frames, _ := dev.Encode([]byte(hello(901, pinnedProfileHashes[901])))
	_ = ws.WriteMessage(websocket.BinaryMessage, frames[0])
	c := <-s.srv.conns
	go func() {
		for range c.frames {
		}
	}()
	if c.waitCodec(time.Second) != codecCompact {
		t.Fatal("not compact")
	}
	time.Sleep(100 * time.Millisecond)
	if c.refusedCode() != "" || c.profile == nil || c.profile.number != 901 || c.maxRx != 512 || c.appliedHeartbeat() != time.Second {
		t.Fatalf("profile hello: refused %q profile %v max_rx %d heartbeat %s", c.refusedCode(), c.profile, c.maxRx, c.appliedHeartbeat())
	}
	if err := c.send(map[string]any{"v": 2, "type": "command", "id": "cmd_x", "seq": 5, "epoch": 1, "resource": "relay1", "command": "set_relay",
		"args": map[string]any{"on": true}, "ttl_ms": 1000}); err != nil {
		t.Fatal(err)
	}
	_ = ws.SetReadDeadline(time.Now().Add(time.Second))
	_, data, err := ws.ReadMessage()
	if err != nil || len(data) != 25 || data[0] != edgecodec.OpCommand || data[24] != 1 {
		t.Fatalf("set_relay in profile numbering: %x %v (want 25 bytes, fixed bool arg)", data, err)
	}
	if c.capabilities(nil) == nil {
		t.Fatal("no capability document expanded from the profile")
	}
}

func TestWelcomeSplitToMaxRx(t *testing.T) {
	for _, codec := range []string{codecJSON, codecCompact} {
		t.Run(codec, func(t *testing.T) {
			ln := listen(t)
			s := newSession(testCfg())
			stop := s.serve(ln)
			defer stop()
			ws, _, err := websocket.DefaultDialer.Dial("ws://"+ln.Addr().String()+"/v1/edge/connect", map[string][]string{"Authorization": {"Bearer " + s.cfg.key}})
			if err != nil {
				t.Fatal(err)
			}
			defer ws.Close()
			dev := edgecodec.NewSession()
			hello := compactHello(simBaseDoc, "")
			hello = strings.Replace(hello, `"max_rx":0`, `"max_rx":1024`, 1)
			tab, _ := edgecodec.DynamicTable([]byte(simBaseDoc))
			dev.SetTable(tab)
			if codec == codecCompact {
				f, _ := dev.Encode([]byte(hello))
				_ = ws.WriteMessage(websocket.BinaryMessage, f[0])
			} else {
				_ = ws.WriteMessage(websocket.TextMessage, []byte(hello))
			}
			c := <-s.srv.conns
			go func() {
				for range c.frames {
				}
			}()
			c.waitCodec(time.Second)
			time.Sleep(50 * time.Millisecond)
			var items []map[string]any
			for i := 0; i < 40; i++ {
				items = append(items, map[string]any{"id": "cmd_" + strconv.Itoa(i), "seq": 100 + i, "generation": 1, "boot": 7, "tracking": "volatile"})
			}
			var seqs []int64
			for i := 0; i < 300; i++ {
				seqs = append(seqs, int64(5000+i))
			}
			_ = c.send(map[string]any{"v": 2, "type": "welcome", "endpoint_id": "ep", "epoch": 1, "generation": 1, "accepted": map[string]any{"relay1": []string{"set_relay"}},
				"pending": map[string]any{}, "limits": map[string]any{}, "recheck": items, "journal_ack": seqs})
			var gotItems []string
			var gotSeqs int
			frames := 0
			for {
				_ = ws.SetReadDeadline(time.Now().Add(500 * time.Millisecond))
				mt, data, err := ws.ReadMessage()
				if err != nil {
					break
				}
				frames++
				body := len(data)
				js := data
				if mt == websocket.BinaryMessage {
					body -= 3
					if js, err = dev.Decode(data); err != nil {
						t.Fatal(err)
					}
				}
				if body > 1024 {
					t.Errorf("frame of %d bytes over max_rx 1024", body)
				}
				var m struct {
					Type    string           `json:"type"`
					Recheck []map[string]any `json:"recheck"`
					Items   []map[string]any `json:"items"`
					Seqs    []int64          `json:"seqs"`
					JAck    []int64          `json:"journal_ack"`
					Hb      int              `json:"heartbeat_s"`
				}
				_ = json.Unmarshal(js, &m)
				if frames == 1 && (m.Type != "welcome" || m.Hb != 1) {
					t.Fatalf("first frame %s heartbeat %d, want the welcome with heartbeat_s 1", m.Type, m.Hb)
				}
				for _, it := range append(m.Recheck, m.Items...) {
					gotItems = append(gotItems, "cmd_"+strconv.Itoa(int(it["seq"].(float64))-100)) // a compact device sees command keys, not ids
				}
				if len(m.Recheck) > recheckBatch || len(m.Items) > recheckBatch {
					t.Errorf("more than %d recheck items in a frame", recheckBatch)
				}
				gotSeqs += len(m.Seqs) + len(m.JAck)
			}
			if len(gotItems) != 40 || gotItems[0] != "cmd_0" || gotItems[39] != "cmd_39" || gotSeqs != 300 || frames < 3 {
				t.Fatalf("%d frames: %d items (%v...), %d seqs", frames, len(gotItems), gotItems[:min(3, len(gotItems))], gotSeqs)
			}
			t.Logf("%s: 40 items and 300 journal acks in %d frames", codec, frames)
		})
	}
}

// An answer that names only a seq (a late compact ack on a new connection) gets its command id back.
func TestSeqOnlyAnswerResolved(t *testing.T) {
	ln := listen(t)
	s := newSession(testCfg())
	stop := s.serve(ln)
	defer stop()
	s.srv.noteSeq(77, "cmd_late")
	ws, _, err := websocket.DefaultDialer.Dial("ws://"+ln.Addr().String()+"/v1/edge/connect", map[string][]string{"Authorization": {"Bearer " + s.cfg.key}})
	if err != nil {
		t.Fatal(err)
	}
	defer ws.Close()
	dev := edgecodec.NewSession()
	tab, _ := edgecodec.DynamicTable([]byte(simBaseDoc))
	dev.SetTable(tab)
	f, _ := dev.Encode([]byte(compactHello(simBaseDoc, "")))
	_ = ws.WriteMessage(websocket.BinaryMessage, f[0])
	// ack: seq 77, res 0, cmd 1, flags 0 (done): a seq this connection never sent.
	_ = ws.WriteMessage(websocket.BinaryMessage, []byte{edgecodec.OpAck, 0, 7, 0, 0, 0, 77, 0, 1, 0})
	c := <-s.srv.conns
	var got []inFrame
	timeout := time.After(2 * time.Second)
	for len(got) < 2 {
		select {
		case fr := <-c.frames:
			got = append(got, fr)
		case <-timeout:
			t.Fatalf("frames: %v", got)
		}
	}
	if got[1].typ != "ack" || str(got[1].m["id"]) != "cmd_late" {
		t.Fatalf("seq-only ack: %v", got[1].m)
	}
}

// A WebSocket silent for 2H + slack is dropped.
func TestSilentConnectionDropped(t *testing.T) {
	ln := listen(t)
	s := newSession(testCfg()) // heartbeat 1 s, slack 3 s: dropped after 5 s
	stop := s.serve(ln)
	defer stop()
	ws, _, err := websocket.DefaultDialer.Dial("ws://"+ln.Addr().String()+"/v1/edge/connect", map[string][]string{"Authorization": {"Bearer " + s.cfg.key}})
	if err != nil {
		t.Fatal(err)
	}
	defer ws.Close()
	_ = ws.WriteMessage(websocket.TextMessage, []byte(compactHello(simBaseDoc, "")))
	c := <-s.srv.conns
	go func() {
		for range c.frames {
		}
	}()
	c.waitCodec(time.Second)
	time.Sleep(50 * time.Millisecond)
	start := time.Now()
	_ = c.send(map[string]any{"v": 2, "type": "welcome", "epoch": 1, "generation": 1, "accepted": map[string]any{}, "pending": map[string]any{}, "limits": map[string]any{}})
	select {
	case <-c.done:
	case <-time.After(10 * time.Second):
		t.Fatal("a silent connection was not dropped")
	}
	if d := time.Since(start); d < 4*time.Second || c.closedBy != "heartbeat_timeout" {
		t.Fatalf("dropped after %s (%s); want 2H + slack = 5 s", d, c.closedBy)
	}
}

func TestApplyHeartbeat(t *testing.T) {
	srv := &server{cfg: config{hbDefault: 120, hbMin: 30, hbMax: 240}}
	for asked, want := range map[int64]int{0: 120, 10: 30, 60: 60, 600: 240} {
		if got := srv.applyHeartbeat(asked); got != time.Duration(want)*time.Second {
			t.Errorf("asked %d: applied %s, want %d s", asked, got, want)
		}
	}
	srv.cfg.heartbeat = 5
	if got := srv.applyHeartbeat(120); got != 5*time.Second {
		t.Errorf("-heartbeat 5: applied %s", got)
	}
}

// ---------------------------------------------------------------------------------------------------------------
// Profiles and vectors.

func TestProfileHashesPinned(t *testing.T) {
	for num, raw := range map[int64][]byte{901: profile901JSON, 902: profile902JSON} {
		if got := profileFileHash(raw); got != pinnedProfileHashes[num] {
			t.Errorf("profile_%d.json hashes to %s, pinned %s: update the pin (and PORTING.md section 4)", num, got, pinnedProfileHashes[num])
		}
		crlf := bytes.ReplaceAll(raw, []byte("\n"), []byte("\r\n"))
		if profileFileHash(crlf) != profileFileHash(raw) {
			t.Errorf("profile %d: the hash depends on line endings", num)
		}
		p := builtinProfiles[num]
		if _, problems := parseDocument(p.doc); problems != nil {
			t.Errorf("profile %d: the expanded capability document does not validate: %v", num, problems)
		}
	}
	if _, code, _ := resolveProfile(json.RawMessage(`{"number":901,"version":2,"hash":"f57b1e6e36914ee9"}`)); code != "unknown_profile" {
		t.Errorf("another version: %s", code)
	}
}

func TestEchoArgsEncodeInProfile(t *testing.T) {
	tab := builtinProfiles[901].table
	rel, dev := edgecodec.NewSession(), edgecodec.NewSession()
	rel.SetTable(tab)
	dev.SetTable(tab)
	cmd := `{"v":2,"type":"command","id":"cmd_e","seq":9,"epoch":1,"resource":"types","command":"echo","args":` + echoArgs + `,"ttl_ms":1000}`
	frames, err := rel.Encode([]byte(cmd))
	if err != nil {
		t.Fatal(err)
	}
	js, err := dev.Decode(frames[0])
	if err != nil {
		t.Fatal(err)
	}
	var m map[string]json.RawMessage
	_ = json.Unmarshal(js, &m)
	if !jsonEqual(m["args"], json.RawMessage(echoArgs)) {
		t.Fatalf("echo args after a round trip: %s", m["args"])
	}
	if !jsonEqual(json.RawMessage(`{"a":18446744073709551615,"b":0.1}`), json.RawMessage(`{"b":0.1,"a":18446744073709551615}`)) ||
		jsonEqual(json.RawMessage(`{"a":18446744073709551615}`), json.RawMessage(`{"a":18446744073709551614}`)) {
		t.Fatal("jsonEqual")
	}
}

func TestCBORKeyKinds(t *testing.T) {
	for hexs, want := range map[string][2]int{
		"a2016161026162":     {2, 0}, // {1:"a", 2:"b"}
		"a2616101616202":     {0, 2}, // {"a":1,"b":2}
		"a201f5646e6f746582": {1, 1}, // {1:true, "note": [..]} (truncated array: not ok)
	} {
		b, _ := hex.DecodeString(hexs)
		ints, texts, _ := cborKeyKinds(b)
		if [2]int{ints, texts} != want {
			t.Errorf("%s: %d %d, want %v", hexs, ints, texts, want)
		}
	}
}

// The vendored vectors (test/vectors) are the codec's own: every frame encodes to its bytes and decodes back.
func TestVendoredVectors(t *testing.T) {
	dir := filepath.Join("..", "test", "vectors")
	codesPath := filepath.Join(dir, "compact_codes.json")
	if *updateVectors {
		b, _ := json.MarshalIndent(edgecodec.CodesJSON(), "", "  ")
		if err := os.WriteFile(codesPath, append(b, '\n'), 0o644); err != nil {
			t.Fatal(err)
		}
	}
	raw, err := os.ReadFile(codesPath)
	if err != nil {
		t.Fatal(err)
	}
	var codes, want any
	_ = json.Unmarshal(raw, &codes)
	b, _ := json.Marshal(edgecodec.CodesJSON())
	_ = json.Unmarshal(b, &want)
	if !reflect.DeepEqual(codes, want) {
		t.Fatal("compact_codes.json differs from edgecodec.CodesJSON() (go test -run TestVendoredVectors -update-vectors)")
	}
	raw, err = os.ReadFile(filepath.Join(dir, "compact_frames.json"))
	if err != nil {
		t.Fatal(err)
	}
	var doc struct {
		Tables struct {
			Profile json.RawMessage `json:"profile"`
			Dynamic json.RawMessage `json:"dynamic_capabilities"`
		} `json:"tables"`
		Frames []struct {
			Name  string          `json:"name"`
			Table string          `json:"table"`
			Dir   string          `json:"dir"`
			JSON  json.RawMessage `json:"json"`
			Hex   string          `json:"hex"`
		} `json:"frames"`
	}
	if err := json.Unmarshal(raw, &doc); err != nil {
		t.Fatal(err)
	}
	var prof edgecodec.Table
	_ = json.Unmarshal(doc.Tables.Profile, &prof)
	dyn, _ := edgecodec.DynamicTable(doc.Tables.Dynamic)
	prime := `{"v":2,"type":"command","id":"cmd_9fK2mQ7xR4tY8wZ1aB3c","seq":1287,"epoch":1,"resource":"relay1","command":"set_relay","args":{"on":true},"ttl_ms":1}`
	session := func(table string) *edgecodec.Session {
		s := edgecodec.NewSession()
		if table == "dynamic" {
			s.SetTable(dyn)
		} else {
			s.SetTable(&prof)
		}
		s.SetGeneration(1)
		s.SetBoot(1)
		_, _ = s.Encode([]byte(prime)) // both ends know seq 1287 (the vectors' sessions)
		return s
	}
	if len(doc.Frames) < 10 {
		t.Fatalf("only %d vectors", len(doc.Frames))
	}
	for _, v := range doc.Frames {
		frames, err := session(v.Table).Encode(v.JSON)
		if err != nil || len(frames) != 1 || hex.EncodeToString(frames[0]) != v.Hex {
			t.Errorf("%s: encodes to %x (%v), the vector says %s", v.Name, frames, err, v.Hex)
			continue
		}
		b, _ := hex.DecodeString(v.Hex)
		if _, err := session(v.Table).Decode(b); err != nil {
			t.Errorf("%s: decode: %v", v.Name, err)
		}
	}
}

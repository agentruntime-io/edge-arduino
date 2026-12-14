package main

// A simulated device in Go, on top of relay/edgecodec, that speaks either codec the way PORTING.md asks a client to:
// hello (capability document or profile), backoff with jitter, the receive path (epoch, ttl, dedupe by id or command
// key), events through an outbox with the window and bucket, state, desired, recheck answers, device-driven
// heartbeat, close revoked, and the -compact client flags (--compact-checks, --profile, --profile-hash, --max-rx).
// The tests run the server's check groups against it in both codecs, so the compact path is tested without a C++
// or MicroPython client.

import (
	"encoding/base64"
	"encoding/json"
	"fmt"
	"math"
	"math/rand"
	"net/http"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/agentruntime-io/agentruntime-mcp-go/relay/edgecodec"
	"github.com/gorilla/websocket"
)

const simBaseDoc = `{"resources":[{"key":"relay1","resource_type":"device","name":"Living room switch",
"commands":{"set_relay":{"class":"undoable","input_schema":{"type":"object","properties":{"on":{"type":"boolean"}},"required":["on"],"additionalProperties":false}}},
"events":{"button_pressed":{"payload_schema":{"type":"object","properties":{"count":{"type":"integer"}}}}},
"state_schema":{"type":"object","properties":{"relay":{"type":"boolean"}}}}]}`

// simTypesResource is what --compact-checks adds: echo, mixed, big, in that order (not alphabetical).
const simTypesResource = `{"key":"types","resource_type":"device","commands":{
"echo":{"class":"read_only","input_schema":{"type":"object","required":["b"]}},
"mixed":{"class":"read_only","input_schema":{"type":"object"}},
"big":{"class":"read_only","input_schema":{"type":"object","properties":{"bytes":{"type":"integer"}},"required":["bytes"]}}}}`

type simOpts struct {
	codec         string
	profile       int64
	profileHash   string
	compactChecks bool
	maxRx         int
	frameCap      int  // the device's own frame cap (results over it are truncated)
	rel           bool // --reliability: a small part of the reliability test device (count, status, emit_test, restart)
}

type simAnswer struct {
	status string
	result json.RawMessage
	err    string
	trunc  bool
}

type simRecord struct {
	id         string
	frame      map[string]any
	sentAt     time.Time
	persistent bool
}

type simDevice struct {
	t    *testing.T
	url  string
	key  string
	opts simOpts

	mu         sync.Mutex
	boot       int64
	generation int64
	answers    map[string]simAnswer // by command id (JSON) or command key (compact)
	highestSeq int64
	relay      bool
	presses    int
	hseq       int64
	sseq       int64
	queue      []*simRecord // not yet sent
	unacked    map[string]*simRecord
	tokens     float64
	tokensAt   time.Time
	lastState  time.Time
	stopped    bool
	burstDone  bool
	failures   int
	tooBig     []int // frames received over max_rx
	connects   int
	pings      int
	revoked    bool
	restart    bool // the restart command ran: the next connection is a new boot
}

func newSimDevice(t *testing.T, addr, key string, o simOpts) *simDevice {
	if o.frameCap == 0 {
		o.frameCap = 64 * 1024
	}
	return &simDevice{t: t, url: "ws://" + addr + "/v1/edge/connect", key: key, opts: o, boot: int64(rand.Intn(1<<30) + 1),
		answers: map[string]simAnswer{}, unacked: map[string]*simRecord{}, tokens: eventBurst, tokensAt: time.Now()}
}

func (d *simDevice) isStopped() bool {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.stopped
}

func (d *simDevice) stop() {
	d.mu.Lock()
	d.stopped = true
	d.mu.Unlock()
}

// backoff is PORTING.md's: random in [cap/2, cap], cap = min(60 s, 2^(n+1) s).
func backoff(n int) time.Duration {
	capS := math.Min(60, math.Pow(2, float64(n+1)))
	return time.Duration((capS/2 + rand.Float64()*capS/2) * float64(time.Second))
}

// run connects until stopped (close revoked, or stop()).
func (d *simDevice) run() {
	for !d.isStopped() {
		ws, resp, err := websocket.DefaultDialer.Dial(d.url, http.Header{"Authorization": {"Bearer " + d.key}})
		if err != nil {
			d.mu.Lock()
			n := d.failures
			d.failures++
			d.mu.Unlock()
			wait := backoff(n)
			if resp != nil && resp.StatusCode == http.StatusOK {
				wait = time.Second
			}
			time.Sleep(wait)
			continue
		}
		d.mu.Lock()
		d.connects++
		d.mu.Unlock()
		refused := d.session(ws)
		_ = ws.Close()
		if d.isStopped() {
			return
		}
		if d.reboot() {
			continue // a new process: it connects at once
		}
		d.mu.Lock()
		n := d.failures
		d.failures++
		d.mu.Unlock()
		wait := backoff(n)
		if refused {
			wait = 150 * time.Second // a profile refusal: the slow refusal backoff (spec 2.6)
		}
		deadline := time.Now().Add(wait)
		for time.Now().Before(deadline) && !d.isStopped() {
			time.Sleep(50 * time.Millisecond)
		}
	}
}

const simRelDoc = `{"resources":[{"key":"rel","resource_type":"device","commands":{
"count":{"class":"read_only","input_schema":{"type":"object"}},
"status":{"class":"read_only","input_schema":{"type":"object"}},
"emit_test":{"class":"undoable","input_schema":{"type":"object","properties":{"event":{"type":"string"},"n":{"type":"integer"}},"required":["event"]}},
"restart":{"class":"undoable","input_schema":{"type":"object"}}},
"events":{"tick":{},"door":{"durability":"persistent"}}}]}`

// reboot applies a restart (the restart command): a greater boot, RAM records gone, persistent ones kept and marked
// for replay without their uptime age.
func (d *simDevice) reboot() bool {
	d.mu.Lock()
	defer d.mu.Unlock()
	if !d.restart {
		return false
	}
	d.restart = false
	d.boot++
	d.failures = 0
	var keep []*simRecord
	for _, r := range append(d.queue, mapValues(d.unacked)...) {
		if r.persistent {
			r.frame["replay"] = true
			delete(r.frame, "age_ms")
			keep = append(keep, r)
		}
	}
	d.queue, d.unacked = keep, map[string]*simRecord{}
	return true
}

func mapValues(m map[string]*simRecord) []*simRecord {
	var out []*simRecord
	for _, v := range m {
		out = append(out, v)
	}
	return out
}

func (d *simDevice) doc() string {
	if d.opts.rel {
		return simRelDoc
	}
	if !d.opts.compactChecks {
		return simBaseDoc
	}
	return strings.Replace(simBaseDoc, `}}]}`, `}},`+simTypesResource+`]}`, 1)
}

// simConn is one connection.
type simConn struct {
	d        *simDevice
	ws       *websocket.Conn
	cs       *edgecodec.Session
	wmu      sync.Mutex
	epoch    int64
	welcomed bool
	hb       time.Duration
	lastRecv time.Time
	pinged   bool
	done     chan struct{}
	refused  bool
}

func (c *simConn) send(frame map[string]any) {
	frame["v"] = protoV
	js, _ := json.Marshal(frame)
	c.wmu.Lock()
	defer c.wmu.Unlock()
	if c.cs == nil {
		_ = c.ws.WriteMessage(websocket.TextMessage, js)
		return
	}
	frames, err := c.cs.Encode(js)
	if err != nil {
		c.d.t.Logf("sim: cannot encode %s: %v", js, err)
		return
	}
	for _, f := range frames {
		_ = c.ws.WriteMessage(websocket.BinaryMessage, f)
	}
}

// session runs one connection; it returns true when the hello was refused (profile refusals).
func (d *simDevice) session(ws *websocket.Conn) bool {
	c := &simConn{d: d, ws: ws, lastRecv: time.Now(), done: make(chan struct{})}
	defer close(c.done)
	if d.opts.codec == codecCompact {
		c.cs = edgecodec.NewSession()
	}
	d.mu.Lock()
	hello := map[string]any{"type": "hello", "fw": "sim-1.0", "heartbeat_s": 0, "max_rx": d.opts.maxRx,
		"device": map[string]any{"lib": "sim/0.3.0", "features": []string{}, "boot": d.boot, "generation": d.generation}}
	if d.opts.rel {
		dev := hello["device"].(map[string]any)
		dev["features"] = []string{"journal", "outbox"}
		dev["journal"] = map[string]any{"id": "a1b2c3d4", "slots": 4}
		dev["outbox"] = map[string]any{"ram": 32, "persistent": 16}
		dev["storage"] = map[string]any{"persistent": true, "journal": map[string]any{"slots": 4, "free": 4, "blocked": 0, "evicted_unretired": 0},
			"outbox": map[string]any{"ram": []int{0, 32}, "persistent": []int{0, 16}}, "oldest_undelivered_s": 0, "dropped_total": 0,
			"fallbacks_total": 0, "write_failures": 0, "degraded": []string{}}
	}
	d.mu.Unlock()
	if d.opts.profile != 0 {
		hash := "0000000000000000"
		if p := builtinProfiles[d.opts.profile]; p != nil {
			hash = p.hash
		}
		if d.opts.profileHash != "" {
			hash = d.opts.profileHash
		}
		hello["profile"] = map[string]any{"number": d.opts.profile, "version": 1, "hash": hash}
		if c.cs != nil {
			if p := builtinProfiles[d.opts.profile]; p != nil {
				c.cs.SetTable(p.table)
			}
		}
	} else {
		hello["capabilities"] = json.RawMessage(d.doc())
		if c.cs != nil {
			tab, _ := edgecodec.DynamicTable([]byte(d.doc()))
			c.cs.SetTable(tab)
		}
	}
	c.send(hello)
	go c.heartbeat()
	go c.pump()
	for {
		mt, data, err := ws.ReadMessage()
		if err != nil {
			return c.refused
		}
		c.d.mu.Lock()
		c.lastRecv = time.Now()
		c.pinged = false
		c.d.mu.Unlock()
		var js []byte
		if c.cs != nil {
			if mt == websocket.TextMessage {
				return false // the other codec mid-session: close (C1)
			}
			if d.opts.maxRx > 0 && len(data)-3 > d.opts.maxRx {
				d.mu.Lock()
				d.tooBig = append(d.tooBig, len(data)-3)
				d.mu.Unlock()
			}
			if _, _, err := edgecodec.Split(data); err != nil {
				c.send(map[string]any{"type": "error", "code": "invalid_frame", "message": err.Error()})
				return false // C2
			}
			if js, err = c.cs.Decode(data); err != nil {
				if data[0] == edgecodec.OpCommand && len(data) >= 7 {
					// Typed args that fail the profile (a missing required field): the refusal path, by seq.
					c.wmu.Lock()
					_ = c.ws.WriteMessage(websocket.BinaryMessage, append([]byte{edgecodec.OpError, 0, 6, 28, 1}, data[3:7]...))
					c.wmu.Unlock()
					continue
				}
				c.send(map[string]any{"type": "error", "code": "invalid_frame", "message": err.Error()})
				continue
			}
		} else {
			if mt != websocket.TextMessage {
				return false
			}
			if d.opts.maxRx > 0 && len(data) > d.opts.maxRx {
				d.mu.Lock()
				d.tooBig = append(d.tooBig, len(data))
				d.mu.Unlock()
			}
			js = data
		}
		var m map[string]json.RawMessage
		if json.Unmarshal(js, &m) != nil {
			continue
		}
		if !c.handle(m) {
			return c.refused
		}
	}
}

// heartbeat pings after H without a frame and gives up after H + 30 s (heartbeatSlack in tests).
func (c *simConn) heartbeat() {
	t := time.NewTicker(20 * time.Millisecond)
	defer t.Stop()
	for {
		select {
		case <-c.done:
			return
		case <-t.C:
		}
		c.d.mu.Lock()
		hb, quiet, pinged := c.hb, time.Since(c.lastRecv), c.pinged
		if hb > 0 && quiet >= hb && !pinged {
			c.pinged = true
			c.d.pings++
		}
		c.d.mu.Unlock()
		if hb == 0 {
			continue
		}
		if quiet >= hb+heartbeatSlack {
			_ = c.ws.Close()
			return
		}
		if quiet >= hb && !pinged {
			c.send(map[string]any{"type": "ping"})
		}
	}
}

// pump sends queued records within the window (8) and the live bucket (10/s, burst 50), and resends unacked ones
// after 30 s.
func (c *simConn) pump() {
	t := time.NewTicker(5 * time.Millisecond)
	defer t.Stop()
	for {
		select {
		case <-c.done:
			return
		case <-t.C:
		}
		d := c.d
		var out []map[string]any
		d.mu.Lock()
		if c.welcomed {
			now := time.Now()
			d.tokens = math.Min(eventBurst, d.tokens+now.Sub(d.tokensAt).Seconds()*eventRate)
			d.tokensAt = now
			for len(d.queue) > 0 && len(d.unacked) < eventWindow && d.tokens >= 1 {
				r := d.queue[0]
				d.queue = d.queue[1:]
				d.tokens--
				r.sentAt = now
				d.unacked[r.id] = r
				out = append(out, r.frame)
			}
			for _, r := range d.unacked {
				if now.Sub(r.sentAt) > 30*time.Second {
					r.sentAt = now
					out = append(out, r.frame)
				}
			}
		}
		d.mu.Unlock()
		for _, f := range out {
			cp := map[string]any{}
			for k, v := range f {
				cp[k] = v
			}
			c.send(cp)
		}
	}
}

func (d *simDevice) emit(count int) {
	if d.opts.rel {
		return
	}
	d.emitEvent("relay1", "button_pressed", map[string]any{"count": count}, false)
}

func (d *simDevice) emitEvent(resource, event string, payload map[string]any, persistent bool) {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.hseq++
	id := fmt.Sprintf("%d.%d.%d", d.generation, d.boot, d.hseq)
	d.queue = append(d.queue, &simRecord{id: id, persistent: persistent, frame: map[string]any{"type": "event", "id": id, "resource": resource,
		"event": event, "payload": payload, "age_ms": 0, "replay": false}})
}

func (c *simConn) report() {
	d := c.d
	d.mu.Lock()
	wait := time.Second - time.Since(d.lastState)
	d.mu.Unlock()
	if wait > 0 {
		time.Sleep(wait)
	}
	d.mu.Lock()
	d.lastState = time.Now()
	d.sseq++
	frame := map[string]any{"type": "state", "resource": "relay1", "state": map[string]any{"relay": d.relay}, "sseq": d.sseq, "age_ms": 0}
	d.mu.Unlock()
	c.send(frame)
}

// handle takes one frame; false ends the connection.
func (c *simConn) handle(m map[string]json.RawMessage) bool {
	d := c.d
	switch str(m["type"]) {
	case "welcome":
		var w struct {
			Epoch      int64            `json:"epoch"`
			Generation int64            `json:"generation"`
			Heartbeat  int64            `json:"heartbeat_s"`
			Recheck    []map[string]any `json:"recheck"`
		}
		_ = json.Unmarshal(mustJSON(m), &w)
		d.mu.Lock()
		first := !c.welcomed
		c.epoch, c.welcomed, c.hb = w.Epoch, true, time.Duration(w.Heartbeat)*time.Second
		d.generation = w.Generation
		d.failures = 0
		burst := !d.burstDone
		d.burstDone = true
		d.presses++
		p := d.presses
		d.mu.Unlock()
		c.recheck(w.Recheck)
		if first {
			go c.report()
			d.emit(p)
			if burst {
				for i := 0; i < 60; i++ {
					d.mu.Lock()
					d.presses++
					p := d.presses
					d.mu.Unlock()
					d.emit(p)
				}
			}
		}
	case "recheck":
		var r struct {
			Items []map[string]any `json:"items"`
		}
		_ = json.Unmarshal(mustJSON(m), &r)
		c.recheck(r.Items)
	case "command":
		c.command(m)
	case "desired":
		var st map[string]any
		_ = json.Unmarshal(m["state"], &st)
		if b, ok := st["relay"].(bool); ok {
			d.mu.Lock()
			d.relay = b
			d.mu.Unlock()
		}
		go c.report()
	case "event_ack":
		var a struct {
			IDs     []string `json:"ids"`
			Refused []struct {
				ID string `json:"id"`
			} `json:"refused"`
		}
		_ = json.Unmarshal(mustJSON(m), &a)
		d.mu.Lock()
		for _, id := range a.IDs {
			delete(d.unacked, id)
		}
		for _, r := range a.Refused {
			delete(d.unacked, r.ID)
		}
		d.mu.Unlock()
	case "error":
		if code := str(m["code"]); code == "profile_mismatch" || code == "unknown_profile" {
			c.refused = true
			return false
		}
	case "close":
		if str(m["reason"]) == "revoked" {
			d.mu.Lock()
			d.stopped, d.revoked = true, true
			d.mu.Unlock()
			return false
		}
	}
	return true
}

func (c *simConn) recheck(items []map[string]any) {
	d := c.d
	for _, it := range items {
		id, _ := it["id"].(string)
		seq, _ := it["seq"].(float64)
		gen, _ := it["generation"].(float64)
		boot, _ := it["boot"].(float64)
		d.mu.Lock()
		a, known := d.answers[id]
		curGen, curBoot, high := d.generation, d.boot, d.highestSeq
		d.mu.Unlock()
		out := map[string]any{"type": "outcome", "id": id, "seq": int64(seq)}
		switch {
		case int64(gen) != curGen:
			out["status"] = "forgotten"
		case known:
			out["status"] = a.status
			if a.result != nil {
				out["result"] = a.result
			}
			if a.err != "" {
				out["error"] = a.err
			}
		case int64(boot) == curBoot && int64(seq) > high:
			out["status"] = "not_executed"
		default:
			out["status"] = "forgotten"
		}
		c.send(out)
	}
}

func (c *simConn) command(m map[string]json.RawMessage) {
	d := c.d
	var cmd struct {
		ID       string          `json:"id"`
		Seq      int64           `json:"seq"`
		Epoch    int64           `json:"epoch"`
		TTL      int64           `json:"ttl_ms"`
		Resource string          `json:"resource"`
		Command  string          `json:"command"`
		Args     json.RawMessage `json:"args"`
	}
	_ = json.Unmarshal(mustJSON(m), &cmd)
	refuse := func(code string) {
		c.send(map[string]any{"type": "error", "code": code, "message": code, "id": cmd.ID})
	}
	d.mu.Lock()
	epoch := c.epoch
	prev, dup := d.answers[cmd.ID]
	d.mu.Unlock()
	if cmd.Epoch != epoch {
		refuse("stale_session")
		return
	}
	if cmd.TTL <= 0 {
		refuse("expired")
		return
	}
	if dup {
		c.ack(cmd.ID, prev, true)
		return
	}
	d.mu.Lock()
	if cmd.Seq > d.highestSeq {
		d.highestSeq = cmd.Seq
	}
	d.mu.Unlock()
	var args map[string]any
	_ = json.Unmarshal(cmd.Args, &args)
	a := simAnswer{status: "done"}
	switch cmd.Resource + "/" + cmd.Command {
	case "rel/count":
		a.result = json.RawMessage(`{"pulse":0,"slow":0,"level":0}`)
	case "rel/status":
		d.mu.Lock()
		ram, pers := 0, 0
		for _, r := range append(append([]*simRecord(nil), d.queue...), mapValues(d.unacked)...) {
			if r.persistent {
				pers++
			} else {
				ram++
			}
		}
		a.result, _ = json.Marshal(map[string]any{"outbox_ram": ram, "outbox_persistent": pers, "boot": d.boot, "generation": d.generation,
			"journal_id": "a1b2c3d4", "budget_left": 60, "storage": map[string]any{"journal": map[string]any{"slots": 4}}})
		d.mu.Unlock()
	case "rel/emit_test":
		ev, _ := args["event"].(string)
		n, _ := args["n"].(float64)
		if n == 0 {
			n = 1
		}
		for i := 0; i < int(n); i++ {
			d.emitEvent("rel", ev, map[string]any{"i": i}, ev == "door")
		}
		kind := "buffered_volatile"
		if ev == "door" {
			kind = "persisted"
		}
		a.result, _ = json.Marshal(map[string]any{"outcomes": map[string]any{kind: int(n)}})
	case "rel/restart":
		d.mu.Lock()
		d.answers[cmd.ID] = a
		d.restart = true
		d.mu.Unlock()
		c.ack(cmd.ID, a, false)
		time.Sleep(100 * time.Millisecond)
		_ = c.ws.Close() // the process exits after the ack; the runner starts it again
		return
	case "relay1/set_relay":
		on, _ := args["on"].(bool)
		d.mu.Lock()
		d.relay = on
		d.mu.Unlock()
		a.result, _ = json.Marshal(map[string]any{"relay": on})
	case "types/echo":
		if _, ok := args["b"]; !ok {
			refuse("invalid_args")
			return
		}
		a.result = cmd.Args
	case "types/mixed":
		a.result = json.RawMessage(`{"n":1,"note":"mixed"}`)
	case "types/big":
		n, _ := args["bytes"].(float64)
		data := strings.Repeat("x", int(n))
		if len(data)+200 > d.opts.frameCap {
			a.trunc = true
		} else {
			a.result, _ = json.Marshal(map[string]any{"data": data})
		}
	default:
		refuse("unknown_command")
		return
	}
	d.mu.Lock()
	d.answers[cmd.ID] = a
	d.mu.Unlock()
	c.ack(cmd.ID, a, false)
}

func (c *simConn) ack(id string, a simAnswer, replayed bool) {
	f := map[string]any{"type": "ack", "id": id, "status": a.status, "replayed": replayed}
	if a.result != nil {
		f["result"] = a.result
	}
	if a.trunc {
		f["result_truncated"] = true
		if c.cs == nil {
			f["result"] = nil
		}
	}
	c.send(f)
}

// --- tests ---

func simConfig(addr string) config {
	return config{addr: addr, key: "are_ep_sim_k", endpointID: "ep_sim", path: "/v1/edge/connect",
		soak: 3 * time.Second, firstWait: 10 * time.Second, eventWait: 10 * time.Second, revokeWait: 2 * time.Second,
		burstMin: 50, outage: time.Minute, heartbeat: 1, hbDefault: 120, hbMin: 30, hbMax: 240, c9Heartbeat: 2 * time.Second}
}

var _ = base64.StdEncoding

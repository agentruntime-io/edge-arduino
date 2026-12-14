package main

// -reliability: the reliability checks RC1-RC10 of the Edge reliability spec (section 12.3), the reference every
// client library ports (edge-micropython runs the same checks). The server plays the platform: it gives each session
// an epoch, keeps the authoritative generation (and bumps it when it sees a storage reset), numbers commands with a
// per-endpoint seq, lists unresolved commands in welcome.recheck, retires journal entries with journal_ack, and
// answers records with event_ack (at once, held, or delayed). The client is the conformance test device
// (test/host/host_client.cpp --reliability, or edge-micropython's unix test client): resource "rel" with the commands
// pulse (final, journal-tracked, counts its executions), count, slow, level, emit_test, status, store_fault, gen,
// restart, factory_reset and resolver, and the events tick (ram), note (ram, drop_newest), door (persistent) and alarm
// (persistent, fallback ram, drop_newest). It keeps a persistent store across restarts, and the run script starts it
// again whenever it exits (a crash at a fault point, the restart command, a factory reset). Faults are asked for in a
// command's args: {"fault": "<point>:<crash|drop>"} at boundaries 3-7 (12.1).
//
// Capacities the checks assume (PORTING.md section 7, the conformance client's settings): journal 4 slots, RAM outbox
// 32 records, persistent outbox 16 slots, a file store (flash write budget 1200 an hour, burst 60).

import (
	"encoding/json"
	"fmt"
	"math"
	"net"
	"os"
	"regexp"
	"sort"
	"strings"
	"sync"
	"time"
)

const numRelChecks = 10

var journalIDPattern = regexp.MustCompile(`^[0-9a-f]{8}$`)

type relRecord struct {
	id                string
	gen, boot, hseq   int64
	typ, event        string
	replay            bool
	at                time.Time
	conn              int
	ranges            [][2]int64
	count             int64
	reason            string
	first             bool // the first time this id arrived
	history, hasState bool
	codec             string
	wire              []byte // the compact frame as it arrived (-compact C8)
	hasAge, hasTS     bool
}

type relCmd struct {
	id, name   string
	seq        int64
	journal    bool
	gen, boot  int64 // the device's generation and boot when sent
	epoch      int64
	stages     []string
	args       map[string]any
	order      string
	frameEpoch int64
	frameSeq   int64
	frameTTL   int64
}

type relConn struct {
	rs        *relSession
	c         *conn
	n         int
	epoch     int64
	boot      int64
	gen       int64
	journalID string
	device    map[string]json.RawMessage
	storage   map[string]json.RawMessage
	hello     chan inFrame
	answers   chan inFrame
	closed    chan struct{}
	// records of this connection
	mu             sync.Mutex
	outstanding    map[string]bool
	maxOutstanding int
	liveTok        float64
	liveAt         time.Time
	replayTok      float64
	replayAt       time.Time
}

type relSession struct {
	s      *session
	cfg    config
	srv    *server
	checks [numRelChecks + 1]*check
	hcheck *check // hello device block

	mu          sync.Mutex
	epoch       int64
	seq         int64
	generation  int64
	journalID   string
	lastBoot    int64
	conns       int
	doc         *document
	accepted    map[string][]string
	records     []relRecord
	seen        map[string]int // id -> times received
	ackMode     string         // now | hold | delay
	held        map[string]bool
	cmds        map[string]*relCmd
	rateIssues  []string
	healths     int
	answersSeen map[string][]map[string]json.RawMessage
	current     *relConn
}

// newRelSession plays the platform for the reliability test device (also used by the -compact check C8).
func newRelSession(s *session) *relSession {
	rs := &relSession{s: s, cfg: s.cfg, srv: s.srv, seen: map[string]int{}, ackMode: "now", held: map[string]bool{},
		cmds: map[string]*relCmd{}, answersSeen: map[string][]map[string]json.RawMessage{}}
	for i := 1; i <= numRelChecks; i++ {
		rs.checks[i] = &check{}
	}
	rs.hcheck = &check{title: "hello carries the v2 device block (boot, generation, journal, outbox, storage)"}
	return rs
}

func (s *session) executeReliability(ln net.Listener) (code int) {
	cfg, srv := s.cfg, s.srv
	rs := newRelSession(s)
	titles := []string{"",
		"Failure boundaries 3-7 of a journal-tracked command (crash and drop): outcome and execution count",
		"Outage: RAM and persistent events beyond capacity; replay order, rates and window; acked drop reports",
		"Restart with undelivered records: persistent records keep their ids, a greater boot, RAM ones gone",
		"Duplicate commands: same connection, after a reconnect, after a restart (journal): replayed, run once",
		"Duplicate events: resends keep their ids; late and repeated acks are harmless",
		"Epoch: a command of an older session is refused; a handler running across a reconnect acks on the new one",
		"Deadlines: an expired admission deadline is refused and nothing runs",
		"Overflow and emit() outcomes: drop_oldest, drop_newest, size, budget, fallback, rate, storage failure",
		"Drain close: waits reconnect_after_ms without a backoff step, honours Retry-After, replays",
		"Journal: eviction rules, journal_full, retire by journal_ack, stale duplicates, latest-wins, factory reset",
	}
	for i := 1; i <= numRelChecks; i++ {
		rs.checks[i].title = titles[i]
	}
	stop := s.serve(ln)
	defer stop()
	if cfg.mqtt {
		b, err := newMQTTBroker(srv)
		if err != nil {
			fmt.Fprintln(os.Stderr, "mqtt:", err)
			return 2
		}
		defer b.close()
		srv.mqtt = b
	}
	fmt.Printf("Edge conformance server: reliability checks RC1-RC10 (%s)%s\n  outage %s; the client pings (heartbeat %s)\n\nStart the reliability client now (it must restart after it exits).\n\n",
		map[bool]string{true: "MQTT", false: "WebSocket"}[cfg.mqtt], s.codecTitle(), cfg.outage, s.heartbeatTitle())
	s.startClient("--reliability", "--store", s.storeDir())
	defer func() {
		if rs.report() > 0 {
			code = 1
		}
	}()
	defer func() {
		if r := recover(); r != nil {
			if a, ok := r.(relAbort); ok {
				rs.logf("ABORT: %s", string(a))
				return
			}
			panic(r)
		}
	}()

	rc := rs.next(cfg.firstWait, "first", nil, nil)
	rs.rc4(&rc)
	rs.rc7(rc)
	rs.rc6(&rc)
	rs.rc1(&rc)
	rs.rc10(&rc)
	rs.rc8(&rc)
	rs.rc5(&rc)
	rs.rc3(&rc)
	rs.rc2(&rc)
	rs.rc9(&rc)
	rs.rc8storage(rc)
	// Done: close revoked, the client stops.
	srv.mu.Lock()
	srv.revoked = true
	srv.mu.Unlock()
	_ = rc.c.send(map[string]any{"v": protoV, "type": "close", "reason": "revoked"})
	time.Sleep(300 * time.Millisecond)
	rc.c.closeRevoked()
	return 0
}

type relAbort string

func (rs *relSession) logf(format string, args ...any) { rs.s.logf(format, args...) }

// abort ends the run: the client did not come back or did not answer at all.
func (rs *relSession) abort(c *check, format string, args ...any) {
	c.fail(format, args...)
	panic(relAbort(fmt.Sprintf(format, args...)))
}

// ---------------------------------------------------------------------------------------------------------------
// Connections: hello, welcome, frame routing, records and their acks.

// next waits for the client's next connection, checks its hello and answers welcome. why: "first", "reconnect",
// "restart" (a new boot of the same store) or "reset" (a factory reset: a new store).
func (rs *relSession) next(wait time.Duration, why string, recheck []map[string]any, journalAck []int64) *relConn {
	var c *conn
	select {
	case c = <-rs.srv.conns:
	case <-time.After(wait):
		rs.abort(rs.hcheck, "the client did not connect within %s (%s)", wait, why)
	}
	rs.mu.Lock()
	rs.conns++
	n := rs.conns
	rs.mu.Unlock()
	rc := &relConn{rs: rs, c: c, n: n, hello: make(chan inFrame, 4), answers: make(chan inFrame, 512), closed: make(chan struct{}),
		outstanding: map[string]bool{}, liveTok: eventBurst, liveAt: time.Now(), replayTok: replayBurst, replayAt: time.Now()}
	go rc.route()
	var h inFrame
	select {
	case h = <-rc.hello:
	case <-rc.closed:
		if code := c.refusedCode(); code != "" {
			rs.abort(rs.hcheck, "connection %d: hello refused %s", n, code)
		}
		rs.abort(rs.hcheck, "connection %d closed before hello", n)
	case <-time.After(10 * time.Second):
		rs.abort(rs.hcheck, "no hello within 10 s on connection %d", n)
	}
	hc := rs.hcheck
	hc.ran = true
	if want, got := rs.cfg.codec, c.codecName(); (want == codecJSON || want == codecCompact) && got != want {
		hc.fail("connection %d: hello in the %s codec; this pass expects %s (start the client with --codec %s)", n, got, want, want)
	}
	_ = json.Unmarshal(h.m["device"], &rc.device)
	_ = json.Unmarshal(rc.device["storage"], &rc.storage)
	var boot, gen int64
	var journal struct {
		ID    string `json:"id"`
		Slots int    `json:"slots"`
	}
	var outbox struct {
		RAM        int `json:"ram"`
		Persistent int `json:"persistent"`
	}
	var features []string
	if json.Unmarshal(rc.device["boot"], &boot) != nil || json.Unmarshal(rc.device["generation"], &gen) != nil {
		hc.fail("connection %d: hello.device has no boot or generation", n)
	}
	if json.Unmarshal(rc.device["journal"], &journal) != nil || !journalIDPattern.MatchString(journal.ID) || journal.Slots < 4 || journal.Slots > 64 {
		hc.fail("connection %d: hello.device.journal must be {\"id\": 8 hex, \"slots\": 4-64}: %s", n, compact(rc.device["journal"]))
	}
	if json.Unmarshal(rc.device["outbox"], &outbox) != nil || outbox.Persistent < 1 {
		hc.fail("connection %d: hello.device.outbox must say the RAM and persistent capacity: %s", n, compact(rc.device["outbox"]))
	}
	_ = json.Unmarshal(rc.device["features"], &features)
	if !contains(features, "journal") || !contains(features, "outbox") {
		hc.fail("connection %d: device.features %v lacks journal or outbox (the test client has a persistent store)", n, features)
	}
	if rc.storage == nil || string(rc.storage["persistent"]) != "true" {
		hc.fail("connection %d: device.storage must be the storage block with persistent: true", n)
	}
	rc.boot, rc.gen, rc.journalID = boot, gen, journal.ID
	doc, problems := parseDocument(c.capabilities(h.m))
	if problems != nil {
		rs.abort(hc, "capability document: %s", strings.Join(problems, "; "))
	}
	rs.mu.Lock()
	first := rs.doc == nil
	if first {
		rs.doc = doc
		rs.accepted = map[string][]string{}
		for _, r := range doc.Resources {
			rs.accepted[r.Key] = sortedKeys(r.Commands)
		}
	}
	// The boot: greater after a restart, the same after a reconnect, 1 on a new store.
	switch {
	case why == "restart" && boot <= rs.lastBoot:
		rs.checks[3].fail("connection %d after a restart: boot %d, not greater than %d", n, boot, rs.lastBoot)
	case why == "reconnect" && boot != rs.lastBoot:
		rs.checks[3].fail("connection %d after a reconnect (same process): boot %d, was %d", n, boot, rs.lastBoot)
	case why == "reset" && boot != 1:
		rs.checks[10].fail("after a factory reset the boot must start again at 1, got %d", boot)
	}
	// Storage reset (section 5.1): a new journal id, or a stored generation of 0 or below control's.
	if first {
		rs.generation = 1
	} else if journal.ID != rs.journalID || gen < rs.generation {
		if why != "reset" {
			rs.checks[10].fail("connection %d: unexpected storage reset (journal %s was %s, generation %d of %d)", n, journal.ID, rs.journalID, gen, rs.generation)
		}
		rs.generation++
		rs.logf("storage reset seen (journal %s, generation %d): generation is now %d", journal.ID, gen, rs.generation)
	} else if gen != rs.generation {
		rs.checks[10].fail("connection %d: the device sent generation %d, the platform's is %d (it must store the welcome's)", n, gen, rs.generation)
	}
	rs.journalID = journal.ID
	rs.lastBoot = boot
	rs.epoch++
	rc.epoch = rs.epoch
	generation := rs.generation
	accepted := rs.accepted
	rs.current = rc
	rs.mu.Unlock()
	welcome := map[string]any{"v": protoV, "type": "welcome", "endpoint_id": rs.cfg.endpointID, "epoch": rc.epoch, "generation": generation,
		"accepted": accepted, "pending": map[string]any{}, "queued": 0,
		"limits": map[string]any{"events_per_s": eventRate, "event_burst": eventBurst, "replay_per_s": replayRate, "replay_burst": replayBurst, "event_window": eventWindow}}
	if len(recheck) > 0 {
		welcome["recheck"] = recheck
	}
	if len(journalAck) > 0 {
		welcome["journal_ack"] = journalAck
	}
	if err := rc.c.send(welcome); err != nil {
		rs.abort(hc, "could not send welcome: %v", err)
	}
	rs.logf("connection %d (%s): boot %d, generation %d, journal %s; welcome epoch %d, generation %d, %d recheck item(s)",
		n, why, boot, gen, journal.ID, rc.epoch, generation, len(recheck))
	return rc
}

func (rc *relConn) route() {
	defer close(rc.closed)
	rs := rc.rs
	for f := range rc.c.frames {
		if f.perr != nil {
			continue
		}
		var v int
		_ = json.Unmarshal(f.m["v"], &v)
		if v != protoV {
			_ = rc.c.send(errFrame("unsupported_version", "v must be 2", ""))
			continue
		}
		switch f.typ {
		case "hello":
			rc.hello <- f
		case "ack", "outcome", "stage":
			rc.answers <- f
		case "error":
			if str(f.m["id"]) != "" {
				rc.answers <- f
			}
		case "event", "events_dropped":
			rs.onRecord(rc, f)
		case "state":
			if string(f.m["history"]) == "true" {
				rs.onRecord(rc, f)
			}
		case "health":
			rs.mu.Lock()
			rs.healths++
			rs.mu.Unlock()
		}
	}
}

// onRecord stores an outbox record (deduped by id), checks the rates and the window, and acks per the ack mode.
func (rs *relSession) onRecord(rc *relConn, f inFrame) {
	id := str(f.m["id"])
	gen, boot, hseq, ok := parseRecordID(id)
	if !ok {
		rs.checks[5].fail("%s with an invalid id %q", f.typ, id)
		_ = rc.c.send(errFrame("invalid_event_id", "the id must be <generation>.<boot>.<hseq>", id))
		return
	}
	rec := relRecord{id: id, gen: gen, boot: boot, hseq: hseq, typ: f.typ, event: str(f.m["event"]), at: f.at, conn: rc.n, reason: str(f.m["reason"]),
		codec: f.codec, hasAge: !absent(f.m["age_ms"]), hasTS: !absent(f.m["ts"])}
	if f.codec == codecCompact {
		rec.wire = f.raw
	}
	rec.replay = string(f.m["replay"]) == "true"
	if f.typ == "events_dropped" {
		_ = json.Unmarshal(f.m["ranges"], &rec.ranges)
		_ = json.Unmarshal(f.m["count"], &rec.count)
	}
	rec.history = f.typ == "state"
	rc.mu.Lock()
	over := false
	if rec.replay {
		rc.replayTok = math.Min(replayBurst, rc.replayTok+f.at.Sub(rc.replayAt).Seconds()*replayRate)
		rc.replayAt = f.at
		over = rc.replayTok < 0.8
		if !over {
			rc.replayTok--
		}
	} else if !rec.history {
		rc.liveTok = math.Min(eventBurst, rc.liveTok+f.at.Sub(rc.liveAt).Seconds()*eventRate)
		rc.liveAt = f.at
		over = rc.liveTok < 0.8
		if !over {
			rc.liveTok--
		}
	}
	rc.outstanding[id] = true
	if len(rc.outstanding) > rc.maxOutstanding {
		rc.maxOutstanding = len(rc.outstanding)
	}
	rc.mu.Unlock()
	rs.mu.Lock()
	if over {
		rs.rateIssues = append(rs.rateIssues, fmt.Sprintf("connection %d: %s %s over the %s rate", rc.n, f.typ, id, map[bool]string{true: "replay (20/s, burst 50)", false: "live (10/s, burst 50)"}[rec.replay]))
	}
	rs.seen[id]++
	rec.first = rs.seen[id] == 1
	rs.records = append(rs.records, rec)
	mode := rs.ackMode
	if mode == "hold" {
		rs.held[id] = true
	}
	rs.mu.Unlock()
	switch mode {
	case "now":
		rc.ack([]string{id})
	case "delay":
		time.AfterFunc(300*time.Millisecond, func() { rc.ack([]string{id}) })
	}
}

func (rc *relConn) ack(ids []string) {
	rc.mu.Lock()
	for _, id := range ids {
		delete(rc.outstanding, id)
	}
	rc.mu.Unlock()
	_ = rc.c.send(map[string]any{"v": protoV, "type": "event_ack", "ids": ids})
}

func (rs *relSession) setAck(mode string) {
	rs.mu.Lock()
	rs.ackMode = mode
	if mode != "hold" {
		rs.held = map[string]bool{}
	}
	rs.mu.Unlock()
}

func (rs *relSession) mark() int {
	rs.mu.Lock()
	defer rs.mu.Unlock()
	return len(rs.records)
}

func (rs *relSession) since(m int) []relRecord {
	rs.mu.Lock()
	defer rs.mu.Unlock()
	return append([]relRecord(nil), rs.records[m:]...)
}

// ---------------------------------------------------------------------------------------------------------------
// Commands.

type cmdOpt struct {
	ttl     int64 // 0: 10 s
	epoch   int64 // 0: the connection's
	seq     int64 // 0: the next seq
	order   string
	id      string
	noTTL   bool
	journal *bool
}

func (rc *relConn) send(name string, args map[string]any, o cmdOpt) *relCmd {
	rs := rc.rs
	rs.mu.Lock()
	seq := o.seq
	if seq == 0 {
		rs.seq++
		seq = rs.seq
	}
	gen := rs.generation
	rs.mu.Unlock()
	if args == nil {
		args = map[string]any{}
	}
	id := o.id
	if id == "" {
		id = newID("cmd_")
	}
	epoch := o.epoch
	if epoch == 0 {
		epoch = rc.epoch
	}
	ttl := o.ttl
	if ttl == 0 && !o.noTTL {
		ttl = 10000
	}
	journal := name == "pulse" || name == "factory_reset"
	if o.journal != nil {
		journal = *o.journal
	}
	frame := map[string]any{"v": protoV, "type": "command", "id": id, "seq": seq, "epoch": epoch, "resource": "rel", "command": name,
		"args": args, "ttl_ms": ttl}
	if journal {
		frame["journal"] = true
	}
	if o.order != "" {
		frame["order"] = o.order
	}
	cmd := &relCmd{id: id, name: name, seq: seq, journal: journal, gen: gen, boot: rc.boot, epoch: rc.epoch, args: args, order: o.order,
		frameEpoch: epoch, frameSeq: seq, frameTTL: ttl}
	rs.mu.Lock()
	rs.cmds[id] = cmd
	rs.mu.Unlock()
	_ = rc.c.send(frame)
	return cmd
}

// resend sends the same command frame again (same id and seq) on rc, with rc's epoch.
func (rc *relConn) resend(cmd *relCmd) {
	frame := map[string]any{"v": protoV, "type": "command", "id": cmd.id, "seq": cmd.seq, "epoch": rc.epoch, "resource": "rel",
		"command": cmd.name, "args": cmd.args, "ttl_ms": 10000}
	if cmd.journal {
		frame["journal"] = true
	}
	if cmd.order != "" {
		frame["order"] = cmd.order
	}
	_ = rc.c.send(frame)
}

// answer waits for the next answer to id on rc (ack, outcome or refusal; stages are noted and skipped). final:
// skip outcome executing without interrupted (the ack follows).
func (rc *relConn) answer(id string, d time.Duration, final bool) (map[string]json.RawMessage, bool) {
	deadline := time.After(d)
	for {
		select {
		case f := <-rc.answers:
			if str(f.m["id"]) != id {
				continue
			}
			if f.typ == "stage" {
				rc.rs.mu.Lock()
				if c := rc.rs.cmds[id]; c != nil {
					c.stages = append(c.stages, str(f.m["stage"]))
				}
				rc.rs.mu.Unlock()
				continue
			}
			if final && f.typ == "outcome" && str(f.m["status"]) == "executing" && string(f.m["interrupted"]) != "true" {
				continue
			}
			m := f.m
			m["type"], _ = json.Marshal(f.typ)
			return m, true
		case <-deadline:
			return nil, false
		case <-rc.closed:
			// Drain what arrived before the close.
			for {
				select {
				case f := <-rc.answers:
					if str(f.m["id"]) == id && f.typ != "stage" {
						m := f.m
						m["type"], _ = json.Marshal(f.typ)
						return m, true
					}
				default:
					return nil, false
				}
			}
		}
	}
}

// call sends a command and waits for a done ack; returns its result.
func (rc *relConn) call(c *check, name string, args map[string]any) map[string]json.RawMessage {
	cmd := rc.send(name, args, cmdOpt{})
	a, ok := rc.answer(cmd.id, 15*time.Second, true)
	if !ok {
		rc.rs.abort(c, "no answer to %s %v within 15 s", name, args)
	}
	if str(a["type"]) != "ack" || str(a["status"]) != "done" {
		rc.rs.abort(c, "%s %v answered %s", name, args, compact(mustJSON(a)))
	}
	var res map[string]json.RawMessage
	_ = json.Unmarshal(a["result"], &res)
	return res
}

func (rc *relConn) counts(c *check) map[string]int {
	res := rc.call(c, "count", nil)
	out := map[string]int{}
	for k, v := range res {
		var n int
		_ = json.Unmarshal(v, &n)
		out[k] = n
	}
	return out
}

type relStatus struct {
	Storage struct {
		Journal struct {
			Slots            int `json:"slots"`
			Free             int `json:"free"`
			Blocked          int `json:"blocked"`
			EvictedUnretired int `json:"evicted_unretired"`
		} `json:"journal"`
		Budget struct {
			Left    int `json:"left"`
			PerHour int `json:"per_hour"`
		} `json:"budget"`
		DroppedTotal   int      `json:"dropped_total"`
		FallbacksTotal int      `json:"fallbacks_total"`
		WriteFailures  int      `json:"write_failures"`
		Degraded       []string `json:"degraded"`
	} `json:"storage"`
	Boot             int64  `json:"boot"`
	Generation       int64  `json:"generation"`
	OutboxRAM        int    `json:"outbox_ram"`
	OutboxPersistent int    `json:"outbox_persistent"`
	BudgetLeft       int    `json:"budget_left"`
	JournalID        string `json:"journal_id"`
}

func (rc *relConn) status(c *check) relStatus {
	res := rc.call(c, "status", nil)
	var st relStatus
	_ = json.Unmarshal(mustJSON(res), &st)
	return st
}

// drained waits until the client's outbox is empty (every record acked).
func (rc *relConn) drained(c *check, d time.Duration) relStatus {
	deadline := time.Now().Add(d)
	for {
		st := rc.status(c)
		if st.OutboxRAM == 0 && st.OutboxPersistent == 0 {
			return st
		}
		if time.Now().After(deadline) {
			c.fail("the outbox did not empty within %s (%d RAM, %d persistent records left)", d, st.OutboxRAM, st.OutboxPersistent)
			return st
		}
		time.Sleep(500 * time.Millisecond)
	}
}

func (rs *relSession) recheckItem(cmd *relCmd) map[string]any {
	tracking := "volatile"
	if cmd.journal {
		tracking = "journal"
	}
	return map[string]any{"id": cmd.id, "seq": cmd.seq, "generation": cmd.gen, "boot": cmd.boot, "tracking": tracking}
}

func outcomesOf(res map[string]json.RawMessage) map[string]int {
	out := map[string]int{}
	var m map[string]int
	_ = json.Unmarshal(res["outcomes"], &m)
	for k, v := range m {
		out[k] = v
	}
	return out
}

// ---------------------------------------------------------------------------------------------------------------
// The checks.

// RC4: duplicate commands on the same connection, after a reconnect and after a restart (journal).
func (rs *relSession) rc4(rcp **relConn) {
	c := rs.checks[4]
	rc := *rcp
	before := rc.counts(c)
	cmd := rc.send("pulse", nil, cmdOpt{})
	a, ok := rc.answer(cmd.id, 10*time.Second, true)
	if !ok || str(a["status"]) != "done" || !recordedTrue(a, rc.c.codecName()) {
		rs.abort(c, "journal-tracked pulse answered %s; want ack done, recorded true", compact(mustJSON(a)))
	}
	rs.mu.Lock()
	stages := strings.Join(rs.cmds[cmd.id].stages, ",")
	rs.mu.Unlock()
	if stages != "received,executing" {
		c.fail("stages of a journal-tracked command: %q, want received,executing before the ack", stages)
	}
	rc.resend(cmd)
	again, ok := rc.answer(cmd.id, 10*time.Second, true)
	if !ok || str(again["type"]) != "ack" || string(again["replayed"]) != "true" || !sameJSON(again["result"], a["result"]) {
		c.fail("repeated journal-tracked id on the same connection answered %s; want the stored ack, replayed: true", compact(mustJSON(again)))
	}
	v := rc.send("slow", map[string]any{"ms": 0}, cmdOpt{})
	va, _ := rc.answer(v.id, 10*time.Second, true)
	rc.resend(v)
	vb, ok := rc.answer(v.id, 10*time.Second, true)
	if !ok || string(vb["replayed"]) != "true" || !sameJSON(va["result"], vb["result"]) {
		c.fail("repeated volatile id answered %s; want the stored ack, replayed: true", compact(mustJSON(vb)))
	}
	// After a reconnect: the same ids again on the new session.
	rc.c.kill()
	rc = rs.next(30*time.Second, "reconnect", nil, nil)
	rc.resend(cmd)
	if x, ok := rc.answer(cmd.id, 10*time.Second, true); !ok || string(x["replayed"]) != "true" {
		c.fail("journal-tracked id after a reconnect answered %s; want replayed", compact(mustJSON(x)))
	}
	rc.resend(v)
	if x, ok := rc.answer(v.id, 10*time.Second, true); !ok || string(x["replayed"]) != "true" {
		c.fail("volatile id after a reconnect answered %s; want replayed (the RAM window survives a reconnect)", compact(mustJSON(x)))
	}
	// After a restart: the journal remembers.
	rc.call(c, "restart", nil)
	rc = rs.next(30*time.Second, "restart", nil, nil)
	rc.resend(cmd)
	if x, ok := rc.answer(cmd.id, 10*time.Second, true); !ok || string(x["replayed"]) != "true" || str(x["status"]) != "done" {
		c.fail("journal-tracked id after a restart answered %s; want replayed from the journal", compact(mustJSON(x)))
	}
	after := rc.counts(c)
	if after["pulse"]-before["pulse"] != 1 || after["slow"]-before["slow"] != 1 {
		c.fail("executions: pulse +%d, slow +%d; want +1 each", after["pulse"]-before["pulse"], after["slow"]-before["slow"])
	} else {
		c.note("same connection, after a reconnect and after a restart: replayed, executed once")
	}
	*rcp = rc
}

// RC7: an expired admission deadline.
func (rs *relSession) rc7(rc *relConn) {
	c := rs.checks[7]
	before := rc.counts(c)
	for _, journal := range []bool{true, false} {
		j := journal
		name := "pulse"
		if !journal {
			name = "slow"
		}
		cmd := rc.send(name, map[string]any{}, cmdOpt{noTTL: true, journal: &j})
		a, ok := rc.answer(cmd.id, 10*time.Second, true)
		if !ok || str(a["type"]) != "error" || str(a["code"]) != "expired" {
			c.fail("%s with ttl_ms 0 answered %s; want error expired", name, compact(mustJSON(a)))
		}
	}
	after := rc.counts(c)
	if after["pulse"] != before["pulse"] || after["slow"] != before["slow"] {
		c.fail("an expired command ran")
	} else {
		c.note("ttl_ms 0: refused expired (journal-tracked and volatile), nothing ran")
	}
}

// RC6: a re-welcome with a higher epoch, then a command of the old epoch; a handler running across a reconnect.
func (rs *relSession) rc6(rcp **relConn) {
	c := rs.checks[6]
	rc := *rcp
	before := rc.counts(c)
	old := rc.epoch
	rs.mu.Lock()
	rs.epoch++
	rc.epoch = rs.epoch
	gen, accepted := rs.generation, rs.accepted
	rs.mu.Unlock()
	_ = rc.c.send(map[string]any{"v": protoV, "type": "welcome", "endpoint_id": rs.cfg.endpointID, "epoch": rc.epoch, "generation": gen,
		"accepted": accepted, "pending": map[string]any{}})
	time.Sleep(200 * time.Millisecond)
	for _, name := range []string{"pulse", "slow"} {
		cmd := rc.send(name, nil, cmdOpt{epoch: old})
		a, ok := rc.answer(cmd.id, 10*time.Second, true)
		if !ok || str(a["type"]) != "error" || str(a["code"]) != "stale_session" {
			c.fail("%s with the old epoch %d after a welcome with epoch %d answered %s; want error stale_session", name, old, rc.epoch, compact(mustJSON(a)))
		}
	}
	mid := rc.counts(c)
	if mid["pulse"] != before["pulse"] || mid["slow"] != before["slow"] {
		c.fail("a command of the old epoch ran")
	} else {
		c.note("re-welcome with epoch %d: commands of epoch %d refused stale_session, not run", rc.epoch, old)
	}
	// A handler running across a reconnect finishes and acks on the new connection.
	slow := rc.send("slow", map[string]any{"ms": 2500}, cmdOpt{})
	time.Sleep(500 * time.Millisecond)
	rc.c.kill()
	rc = rs.next(30*time.Second, "reconnect", nil, nil)
	a, ok := rc.answer(slow.id, 15*time.Second, true)
	switch {
	case !ok:
		c.fail("no ack on the new connection for a handler that was running when the connection dropped")
	case str(a["type"]) != "ack" || str(a["status"]) != "done":
		c.fail("the handler running across the reconnect answered %s on the new connection", compact(mustJSON(a)))
	default:
		c.note("a handler running across a reconnect acked on connection %d", rc.n)
	}
	after := rc.counts(c)
	if after["slow"]-mid["slow"] != 1 {
		c.fail("the slow handler ran %d times; want 1", after["slow"]-mid["slow"])
	}
	*rcp = rc
}

type faultRow struct {
	point int
	kind  string
	want  string // not_executed, interrupted, done; with the resolver: resolved_done, resolved_failed
	delta int
}

// faultRun sends a pulse with a fault, follows the client to its next connection and checks the outcome and the
// execution count. ackJournal: send journal_ack for the final outcome (the platform committed it).
func (rs *relSession) faultRun(c *check, rcp **relConn, row faultRow, ackJournal bool) *relCmd {
	rc := *rcp
	before := rc.counts(c)
	cmd := rc.send("pulse", map[string]any{"fault": fmt.Sprintf("%d:%s", row.point, row.kind)}, cmdOpt{})
	select {
	case <-rc.closed:
	case <-time.After(15 * time.Second):
		rs.abort(c, "boundary %d %s: the connection did not end", row.point, row.kind)
	}
	why := "restart"
	if row.kind == "drop" {
		why = "reconnect"
	}
	rc = rs.next(60*time.Second, why, []map[string]any{rs.recheckItem(cmd)}, nil)
	a, ok := rc.answer(cmd.id, 15*time.Second, true)
	got := "none"
	if ok {
		st := str(a["status"])
		switch {
		case str(a["type"]) == "outcome" && st == "executing" && string(a["interrupted"]) == "true":
			got = "interrupted"
		case string(a["resolved"]) == "true" && (st == "done" || st == "failed"):
			got = "resolved_" + st
		case st == "done" || st == "not_executed" || st == "failed" || st == "forgotten":
			got = st
		default:
			got = str(a["type"]) + " " + st
		}
	}
	after := rc.counts(c)
	delta := after["pulse"] - before["pulse"]
	label := fmt.Sprintf("boundary %d %-5s", row.point, row.kind)
	switch {
	case got != row.want:
		c.fail("%s: outcome %s (%s); want %s", label, got, compact(mustJSON(a)), row.want)
	case delta != row.delta:
		c.fail("%s: executed %d times; want %d", label, delta, row.delta)
	default:
		c.note("%s: %s, executed %d", label, got, delta)
	}
	if delta > 1 {
		c.fail("%s: executed twice", label)
	}
	if ackJournal && got != "not_executed" {
		_ = rc.c.send(map[string]any{"v": protoV, "type": "journal_ack", "seqs": []int64{cmd.seq}})
	}
	*rcp = rc
	return cmd
}

// RC1: the device-side rows of the failure-boundary matrix (12.1), and the resolver variant.
func (rs *relSession) rc1(rcp **relConn) {
	c := rs.checks[1]
	rows := []faultRow{
		{3, "crash", "not_executed", 0}, {3, "drop", "done", 1},
		{4, "crash", "interrupted", 0}, {4, "drop", "done", 1},
		{5, "crash", "interrupted", 0}, {5, "drop", "done", 1},
		{6, "crash", "interrupted", 1}, {6, "drop", "done", 1},
		{7, "crash", "done", 1}, {7, "drop", "done", 1},
	}
	for _, row := range rows {
		rs.faultRun(c, rcp, row, true)
	}
	// The resolver reads the hardware (here: the test state) and answers a verdict, journaled as v.
	(*rcp).call(c, "resolver", map[string]any{"mode": "counter"})
	rs.faultRun(c, rcp, faultRow{4, "crash", "resolved_failed", 0}, true)
	rs.faultRun(c, rcp, faultRow{6, "crash", "resolved_done", 1}, true)
	(*rcp).call(c, "resolver", map[string]any{"mode": "off"})
}

// RC10: the journal's rules.
func (rs *relSession) rc10(rcp **relConn) {
	c := rs.checks[10]
	// journal_full: every slot an unretired interrupted entry.
	st := (*rcp).status(c)
	slots := st.Storage.Journal.Slots
	var seqs []int64
	for i := 0; i < slots; i++ {
		cmd := rs.faultRun(c, rcp, faultRow{4, "crash", "interrupted", 0}, false)
		seqs = append(seqs, cmd.seq)
	}
	rc := *rcp
	var hj struct {
		Blocked int `json:"blocked"`
	}
	_ = json.Unmarshal(rc.storage["journal"], &hj)
	if hj.Blocked != slots {
		c.fail("hello storage.journal.blocked %d with %d unretired interrupted entries", hj.Blocked, slots)
	}
	before := rc.counts(c)
	full := rc.send("pulse", nil, cmdOpt{})
	if a, ok := rc.answer(full.id, 10*time.Second, true); !ok || str(a["code"]) != "journal_full" {
		c.fail("with every slot unresolved a pulse answered %s; want error journal_full", compact(mustJSON(a)))
	} else {
		c.note("%d unretired interrupted entries: journal_full, never evicted", slots)
	}
	if st := rc.status(c); !contains(st.Storage.Degraded, "journal_full") {
		c.fail("storage.degraded %v lacks journal_full", st.Storage.Degraded)
	}
	_ = rc.c.send(map[string]any{"v": protoV, "type": "journal_ack", "seqs": seqs})
	time.Sleep(200 * time.Millisecond)
	ok1 := rc.send("pulse", nil, cmdOpt{})
	if a, ok := rc.answer(ok1.id, 10*time.Second, true); !ok || str(a["status"]) != "done" {
		c.fail("after journal_ack retired them, a pulse answered %s; want done", compact(mustJSON(a)))
	} else {
		c.note("journal_ack retired them: the next pulse ran")
	}
	// Eviction of unretired finished entries (counted) and the high-water mark against an evicted duplicate.
	var five []*relCmd
	for i := 0; i < slots+1; i++ {
		cmd := rc.send("pulse", nil, cmdOpt{})
		if a, ok := rc.answer(cmd.id, 10*time.Second, true); !ok || str(a["status"]) != "done" {
			c.fail("pulse %d of the eviction run answered %s", i+1, compact(mustJSON(a)))
		}
		five = append(five, cmd)
	}
	if st := rc.status(c); st.Storage.Journal.EvictedUnretired < 1 {
		c.fail("storage.journal.evicted_unretired %d after %d unretired pulses into %d slots", st.Storage.Journal.EvictedUnretired, slots+1, slots)
	}
	mid := rc.counts(c)
	rc.resend(five[0])
	if a, ok := rc.answer(five[0].id, 10*time.Second, true); !ok || str(a["code"]) != "stale_command" {
		c.fail("a duplicate of an evicted command answered %s; want error stale_command", compact(mustJSON(a)))
	} else {
		c.note("a duplicate of an evicted command: stale_command, not run")
	}
	// Latest-wins: an older seq of the same command is refused.
	lv := rc.send("level", map[string]any{"level": 2}, cmdOpt{order: "latest"})
	if a, ok := rc.answer(lv.id, 10*time.Second, true); !ok || str(a["status"]) != "done" {
		c.fail("level (latest) answered %s", compact(mustJSON(a)))
	}
	older := rc.send("level", map[string]any{"level": 1}, cmdOpt{order: "latest", seq: lv.seq - 1})
	if a, ok := rc.answer(older.id, 10*time.Second, true); !ok || str(a["code"]) != "superseded" {
		c.fail("an older level (latest-wins) answered %s; want error superseded", compact(mustJSON(a)))
	} else {
		c.note("latest-wins: an older seq refused superseded")
	}
	after := rc.counts(c)
	if after["pulse"] != mid["pulse"] || after["level"]-mid["level"] != 1 {
		c.fail("executions after the refusals: pulse +%d, level +%d; want +0 and +1", after["pulse"]-mid["pulse"], after["level"]-mid["level"])
	}
	_ = before
	// Factory reset: a new store, a new generation; old items answer forgotten; new records carry it.
	old := five[len(five)-1]
	oldJournal := rc.journalID
	rc.call(c, "factory_reset", nil)
	rs.mu.Lock()
	newGen := rs.generation + 1
	rs.mu.Unlock()
	item := rs.recheckItem(old)
	rc = rs.next(30*time.Second, "reset", []map[string]any{item}, nil)
	if rc.journalID == oldJournal || rc.gen != 0 {
		c.fail("after a factory reset: journal %s (was %s), generation %d; want a new journal id and generation 0", rc.journalID, oldJournal, rc.gen)
	}
	if a, ok := rc.answer(old.id, 10*time.Second, true); !ok || str(a["status"]) != "forgotten" {
		c.fail("an item of the old generation after a factory reset answered %s; want forgotten", compact(mustJSON(a)))
	}
	m := rs.mark()
	rc.call(c, "emit_test", map[string]any{"event": "tick", "n": 1})
	time.Sleep(1 * time.Second)
	recs := rs.since(m)
	if len(recs) == 0 || recs[0].gen != newGen || recs[0].boot != 1 {
		c.fail("the first record after the reset: %v; want generation %d, boot 1", recs, newGen)
	} else {
		c.note("factory reset: generation %d, old items forgotten, records %s", newGen, recs[0].id)
	}
	*rcp = rc
}

// RC8: overflow and emit() outcomes (the storage failure part runs last: rc8storage).
func (rs *relSession) rc8(rcp **relConn) {
	c := rs.checks[8]
	rc := *rcp
	rc.drained(c, 30*time.Second)
	res := outcomesOf(rc.call(c, "emit_test", map[string]any{"event": "note", "n": 40}))
	if res["buffered_volatile"] != 32 || res["rejected_capacity"] != 8 {
		c.fail("40 note (ram, drop_newest) into 32 RAM slots: %v; want 32 buffered_volatile, 8 rejected_capacity", res)
	} else {
		c.note("drop_newest: 32 buffered_volatile, 8 rejected_capacity")
	}
	rc.drained(c, 30*time.Second)
	m := rs.mark()
	res = outcomesOf(rc.call(c, "emit_test", map[string]any{"event": "tick", "n": 40}))
	rc.drained(c, 30*time.Second)
	var dropped int64
	for _, r := range rs.since(m) {
		if r.typ == "events_dropped" && r.first && r.event == "tick" && r.reason == "overflow" {
			dropped += r.count
		}
	}
	if res["buffered_volatile"] != 40 || dropped != 8 {
		c.fail("40 tick (ram, drop_oldest) into 32 RAM slots: %v, %d reported dropped; want 40 buffered_volatile, a drop report of 8", res, dropped)
	} else {
		c.note("drop_oldest: 40 buffered_volatile, the 8 oldest reported in an acked drop report")
	}
	res = outcomesOf(rc.call(c, "emit_test", map[string]any{"event": "door", "bytes": 300}))
	res2 := outcomesOf(rc.call(c, "emit_test", map[string]any{"event": "alarm", "bytes": 300}))
	res3 := outcomesOf(rc.call(c, "emit_test", map[string]any{"event": "undeclared"}))
	if res["rejected_size"] != 1 || res2["buffered_volatile"] != 1 || res3["not_accepted"] != 1 {
		c.fail("size and declaration outcomes: door 300 B %v, alarm 300 B %v, undeclared %v", res, res2, res3)
	} else {
		c.note("door over 256 B rejected_size; alarm (fallback ram) buffered_volatile; undeclared not_accepted")
	}
	st := rc.drained(c, 30*time.Second)
	left := st.BudgetLeft
	n := left/2 + 5
	res = outcomesOf(rc.call(c, "emit_test", map[string]any{"event": "door", "n": n}))
	st2 := rc.status(c)
	if res["persisted"] < left/2-1 || res["persisted"] > left/2+1 || res["rejected_budget"] < 3 {
		c.fail("%d door with %d budget writes left: %v; want about %d persisted, the rest rejected_budget", n, left, res, left/2)
	} else if !contains(st2.Storage.Degraded, "budget_exhausted") && !contains(st2.Storage.Degraded, "budget_low") {
		c.fail("after spending the budget storage.degraded is %v", st2.Storage.Degraded)
	} else {
		c.note("budget: %d persisted, %d rejected_budget; degraded %v", res["persisted"], res["rejected_budget"], st2.Storage.Degraded)
	}
	fb := st2.Storage.FallbacksTotal
	res = outcomesOf(rc.call(c, "emit_test", map[string]any{"event": "alarm", "n": 1}))
	st3 := rc.status(c)
	if res["buffered_volatile"] != 1 || st3.Storage.FallbacksTotal != fb+1 {
		c.fail("alarm (fallback ram) with the budget spent: %v, fallbacks_total %d -> %d", res, fb, st3.Storage.FallbacksTotal)
	} else {
		c.note("budget spent: alarm (fallback ram) buffered_volatile, fallbacks_total counted")
	}
	res = outcomesOf(rc.call(c, "emit_test", map[string]any{"event": "tick", "n": 300, "pump": true}))
	if res["rejected_rate"] < 1 {
		c.fail("300 tick emitted while connected, faster than 10/s, with the RAM outbox full: %v; want some rejected_rate", res)
	} else {
		c.note("connected, over the live rate, RAM outbox full: %d rejected_rate", res["rejected_rate"])
	}
	rc.drained(c, 60*time.Second)
}

// rc8storage is RC8's storage failure part: a failing store refuses persistent events and journal-tracked commands.
func (rs *relSession) rc8storage(rc *relConn) {
	c := rs.checks[8]
	before := rc.counts(c)
	rc.call(c, "store_fault", map[string]any{"fail": true})
	res := outcomesOf(rc.call(c, "emit_test", map[string]any{"event": "door"}))
	res2 := outcomesOf(rc.call(c, "emit_test", map[string]any{"event": "alarm"}))
	p := rc.send("pulse", nil, cmdOpt{})
	a, _ := rc.answer(p.id, 10*time.Second, true)
	st := rc.status(c)
	rc.call(c, "store_fault", map[string]any{"fail": false})
	after := rc.counts(c)
	switch {
	case res["storage_failed"] != 1 || res2["buffered_volatile"] != 1:
		c.fail("failing store: door %v, alarm %v; want storage_failed, buffered_volatile", res, res2)
	case str(a["code"]) != "storage_failed" || after["pulse"] != before["pulse"]:
		c.fail("failing store: pulse answered %s (executed %d); want error storage_failed, not run", compact(mustJSON(a)), after["pulse"]-before["pulse"])
	case !contains(st.Storage.Degraded, "storage_failed") || st.Storage.WriteFailures < 1:
		c.fail("failing store: degraded %v, write_failures %d", st.Storage.Degraded, st.Storage.WriteFailures)
	default:
		c.note("failing store: door storage_failed, alarm buffered_volatile, pulse refused storage_failed; degraded storage_failed")
	}
}

// RC5: resends keep their ids; late and repeated acks.
func (rs *relSession) rc5(rcp **relConn) {
	c := rs.checks[5]
	rc := *rcp
	rc.drained(c, 30*time.Second)
	rs.setAck("hold")
	m := rs.mark()
	rc.call(c, "emit_test", map[string]any{"event": "tick", "n": 3})
	time.Sleep(time.Second)
	var ids []string
	for _, r := range rs.since(m) {
		if r.first && r.typ == "event" {
			ids = append(ids, r.id)
		}
	}
	if len(ids) != 3 {
		rs.abort(c, "3 tick emitted, %d records arrived", len(ids))
	}
	rs.logf("holding the acks of %v for 33 s", ids)
	time.Sleep(33 * time.Second)
	resent := map[string]bool{}
	for _, r := range rs.since(m) {
		if !r.first && contains(ids, r.id) {
			resent[r.id] = true
		}
	}
	if len(resent) != 3 {
		c.fail("after 30 s without an answer %d of 3 records were sent again; want all, with the same ids", len(resent))
	} else {
		c.note("unacked for 30 s: sent again with the same ids")
	}
	rs.setAck("now")
	rc.ack(ids)
	rc.ack(ids)                       // repeated
	rc.ack([]string{"1.99999.12345"}) // unknown
	st := rc.drained(c, 10*time.Second)
	m2 := rs.mark()
	time.Sleep(2 * time.Second)
	for _, r := range rs.since(m2) {
		if contains(ids, r.id) {
			c.fail("record %s sent again after its ack", r.id)
		}
	}
	if st.OutboxRAM == 0 {
		c.note("late, repeated and unknown acks: outbox empty, nothing sent again")
	}
}

// RC3: a restart with undelivered records.
func (rs *relSession) rc3(rcp **relConn) {
	c := rs.checks[3]
	rc := *rcp
	rc.drained(c, 30*time.Second)
	rs.setAck("hold")
	m := rs.mark()
	rc.call(c, "emit_test", map[string]any{"event": "door", "n": 3})
	rc.call(c, "emit_test", map[string]any{"event": "tick", "n": 3})
	time.Sleep(time.Second)
	var doors, ticks []string
	oldBoot := rc.boot
	for _, r := range rs.since(m) {
		if r.first && r.event == "door" && r.typ == "event" {
			doors = append(doors, r.id)
		}
		if r.first && r.event == "tick" && r.typ == "event" {
			ticks = append(ticks, r.id)
		}
	}
	if len(doors) != 3 || len(ticks) != 3 {
		rs.abort(c, "emitted 3 door and 3 tick, got %d and %d records", len(doors), len(ticks))
	}
	rc.call(c, "restart", nil)
	rs.setAck("now")
	m2 := rs.mark()
	rc = rs.next(30*time.Second, "restart", nil, nil)
	time.Sleep(3 * time.Second)
	got := map[string]bool{}
	for _, r := range rs.since(m2) {
		got[r.id] = true
		if r.typ == "events_dropped" && r.boot == oldBoot {
			c.fail("a drop report %s for the old boot: RAM records lost in a restart leave a plain gap", r.id)
		}
		if contains(doors, r.id) && !r.replay {
			c.fail("persistent record %s replayed without replay: true", r.id)
		}
	}
	for _, id := range doors {
		if !got[id] {
			c.fail("persistent record %s was not sent again after the restart", id)
		}
	}
	for _, id := range ticks {
		if got[id] {
			c.fail("RAM record %s came back after a restart", id)
		}
	}
	if rc.boot <= oldBoot {
		c.fail("boot %d after the restart, was %d", rc.boot, oldBoot)
	}
	rc.drained(c, 15*time.Second)
	rc.c.kill()
	m3 := rs.mark()
	rc = rs.next(30*time.Second, "reconnect", nil, nil)
	time.Sleep(2 * time.Second)
	for _, r := range rs.since(m3) {
		if contains(doors, r.id) {
			c.fail("record %s sent again after its ack", r.id)
		}
	}
	c.note("restart: persistent %v kept their ids (boot %d -> %d), RAM ones gone without a drop report, no resend after acks", doors, oldBoot, rc.boot)
	*rcp = rc
}

// RC2: an outage beyond capacity.
func (rs *relSession) rc2(rcp **relConn) {
	c := rs.checks[2]
	rc := *rcp
	rc.drained(c, 30*time.Second)
	rc.call(c, "gen", map[string]any{"tick_ms": 250, "door_ms": 4000})
	time.Sleep(2 * time.Second)
	gen, boot := rc.gen, rc.boot
	rs.mu.Lock()
	gen = rs.generation
	rs.mu.Unlock()
	rs.srv.mu.Lock()
	rs.srv.refuseUntil = time.Now().Add(rs.cfg.outage)
	rs.srv.mu.Unlock()
	rc.c.kill()
	rs.logf("outage: refusing connects for %s while the client emits tick every 250 ms and door every 4 s", rs.cfg.outage)
	rs.setAck("delay")
	rc = rs.next(rs.cfg.outage+90*time.Second, "reconnect", nil, nil)
	m := rs.mark()
	rc.call(c, "gen", map[string]any{"tick_ms": 0, "door_ms": 0})
	st := rc.drained(c, 120*time.Second)
	rs.setAck("now")
	recs := rs.since(m)
	// Order: replayed records arrive oldest first by (generation, boot, hseq).
	var last [3]int64
	for _, r := range recs {
		if !r.first || !r.replay {
			continue
		}
		k := [3]int64{r.gen, r.boot, r.hseq}
		if k[0] < last[0] || (k[0] == last[0] && (k[1] < last[1] || (k[1] == last[1] && k[2] < last[2]))) {
			c.fail("replayed record %s arrived after %d.%d.%d (oldest first)", r.id, last[0], last[1], last[2])
			break
		}
		last = k
	}
	rc.mu.Lock()
	win := rc.maxOutstanding
	rc.mu.Unlock()
	if win > eventWindow {
		c.fail("%d records unacked in flight; the window is %d", win, eventWindow)
	}
	rs.mu.Lock()
	issues := append([]string(nil), rs.rateIssues...)
	all := append([]relRecord(nil), rs.records...)
	rs.mu.Unlock()
	for _, is := range issues {
		c.fail("%s", is)
	}
	// Exact accounting for this boot: every hseq from 1 to the highest arrived once, as a record, a drop report or
	// inside a drop report's ranges. A gap would be a lost record; an overlap a record both sent and reported dropped.
	have := map[int64]int{}
	var max int64
	var reports int
	var droppedTicks, droppedDoors int64
	for _, r := range all {
		if r.gen != gen || r.boot != boot || !r.first {
			continue
		}
		have[r.hseq]++
		if r.hseq > max {
			max = r.hseq
		}
		if r.typ == "events_dropped" {
			reports++
			for _, rg := range r.ranges {
				for h := rg[0]; h <= rg[1]; h++ {
					have[h]++
					if h > max {
						max = h
					}
				}
			}
			if r.event == "tick" {
				droppedTicks += r.count
			} else if r.event == "door" {
				droppedDoors += r.count
			}
		}
	}
	var gaps, overlaps []int64
	for h := int64(1); h <= max; h++ {
		switch have[h] {
		case 0:
			gaps = append(gaps, h)
		case 1:
		default:
			overlaps = append(overlaps, h)
		}
	}
	if len(gaps) > 0 {
		c.fail("boot %d: %d hseq(s) neither delivered nor reported dropped, first %v", boot, len(gaps), first(gaps, 5))
	}
	if len(overlaps) > 0 {
		c.fail("boot %d: %d hseq(s) both delivered and reported dropped, first %v", boot, len(overlaps), first(overlaps, 5))
	}
	if droppedTicks == 0 {
		c.fail("no drop report for tick after an outage of %s at 4 a second into 32 RAM slots", rs.cfg.outage)
	}
	if st.OutboxRAM != 0 || st.OutboxPersistent != 0 {
		c.fail("outbox not empty after the acks")
	}
	c.note("outage %s: hseq 1-%d of boot %d accounted for exactly once; %d drop reports (tick %d, door %d); window max %d; replay oldest first",
		rs.cfg.outage, max, boot, reports, droppedTicks, droppedDoors, win)
	*rcp = rc
}

// RC9: the drain close (section 7.3) and Retry-After.
func (rs *relSession) rc9(rcp **relConn) {
	c := rs.checks[9]
	rc := *rcp
	rc.drained(c, 30*time.Second)
	rs.setAck("hold")
	m := rs.mark()
	rc.call(c, "emit_test", map[string]any{"event": "tick", "n": 3})
	time.Sleep(500 * time.Millisecond)
	var ids []string
	for _, r := range rs.since(m) {
		if r.first && r.typ == "event" {
			ids = append(ids, r.id)
		}
	}
	for len(rs.srv.attempts) > 0 {
		<-rs.srv.attempts
	}
	const hint = 3000
	rs.srv.setPlan(503) // the first attempt after the hint is refused: the retry after it shows the backoff step
	closeAt := time.Now()
	_ = rc.c.send(map[string]any{"v": protoV, "type": "close", "reason": "server_shutdown", "reconnect_after_ms": hint})
	time.Sleep(100 * time.Millisecond)
	rc.c.kill()
	a1, ok := rs.s.waitAttempt(15 * time.Second)
	if !ok {
		rs.abort(c, "no attempt within 15 s of close server_shutdown")
	}
	a2, ok := rs.s.waitAttempt(15 * time.Second)
	if !ok {
		rs.abort(c, "no attempt after the refused one")
	}
	g1, g2 := a1.at.Sub(closeAt), a2.at.Sub(a1.at)
	if g1 < hint*time.Millisecond || g1 > (hint+2000)*time.Millisecond {
		c.fail("reconnected %.2f s after close server_shutdown with reconnect_after_ms %d; want %d-%d ms", g1.Seconds(), hint, hint, hint+2000)
	}
	if g2 > 2300*time.Millisecond {
		c.fail("the retry after a refused attempt came %.2f s later: the hint counted a backoff step (want 1-2 s)", g2.Seconds())
	}
	rs.setAck("now")
	m2 := rs.mark()
	rc = rs.next(30*time.Second, "reconnect", nil, nil)
	time.Sleep(2 * time.Second)
	replayed := 0
	for _, r := range rs.since(m2) {
		if contains(ids, r.id) && r.replay {
			replayed++
		}
	}
	if replayed != len(ids) {
		c.fail("%d of %d unacked records replayed after the drain close", replayed, len(ids))
	}
	c.note("close server_shutdown: reconnected after %.2f s (hint %d ms), retry %.2f s after a refusal (no backoff step), %d records replayed",
		g1.Seconds(), hint, g2.Seconds(), replayed)
	if !rs.cfg.mqtt {
		// A draining router refuses with 503 and Retry-After: the client waits that long.
		rs.srv.mu.Lock()
		rs.srv.retryAfterS = 4
		rs.srv.mu.Unlock()
		rs.srv.setPlan(503)
		for len(rs.srv.attempts) > 0 {
			<-rs.srv.attempts
		}
		rc.c.kill()
		b1, ok1 := rs.s.waitAttempt(15 * time.Second)
		b2, ok2 := rs.s.waitAttempt(15 * time.Second)
		rs.srv.mu.Lock()
		rs.srv.retryAfterS = 0
		rs.srv.mu.Unlock()
		if !ok1 || !ok2 {
			rs.abort(c, "no attempts around a 503 with Retry-After")
		}
		if g := b2.at.Sub(b1.at); g < 4*time.Second || g > 6*time.Second {
			c.fail("after 503 with Retry-After: 4 the client came back after %.2f s; want 4-6 s", g.Seconds())
		} else {
			c.note("503 with Retry-After: 4: came back after %.2f s", g.Seconds())
		}
		rc = rs.next(30*time.Second, "reconnect", nil, nil)
	} else {
		c.note("Retry-After: not over MQTT (a CONNACK carries none)")
	}
	*rcp = rc
}

func first(v []int64, n int) []int64 {
	if len(v) > n {
		return v[:n]
	}
	return v
}

func (rs *relSession) report() int {
	fmt.Printf("\nEdge reliability conformance results (%s)\n", map[bool]string{true: "MQTT", false: "WebSocket"}[rs.cfg.mqtt])
	failed := 0
	h := rs.hcheck
	res := "PASS"
	if !h.ran {
		res = "NOT RUN"
		failed++
	} else if h.failed {
		res = "FAIL"
		failed++
	}
	fmt.Printf(" H. %-7s %s\n", res, h.title)
	for _, n := range h.notes {
		fmt.Printf("            %s\n", n)
	}
	for i := 1; i <= numRelChecks; i++ {
		c := rs.checks[i]
		res := "PASS"
		if !c.ran {
			res = "NOT RUN"
			failed++
		} else if c.failed {
			res = "FAIL"
			failed++
		}
		fmt.Printf("RC%-2d %-7s %s\n", i, res, c.title)
		for _, n := range c.notes {
			fmt.Printf("            %s\n", n)
		}
	}
	rs.mu.Lock()
	fmt.Printf("\n%d connections, %d records (%d distinct), %d health frames\n", rs.conns, len(rs.records), len(rs.seen), rs.healths)
	rs.mu.Unlock()
	if failed == 0 {
		fmt.Printf("\nAll %d reliability checks passed.\n", numRelChecks+1)
	} else {
		fmt.Printf("\n%d of %d reliability checks did not pass.\n", failed, numRelChecks+1)
	}
	return failed
}

var _ = sort.Strings

// recordedTrue: the answer says its outcome was recorded. The compact codec sends only "unrecorded" (ack flag bit3),
// so there an answer without recorded: false was recorded.
func recordedTrue(a map[string]json.RawMessage, codec string) bool {
	if codec == codecCompact {
		return string(a["recorded"]) != "false"
	}
	return string(a["recorded"]) == "true"
}

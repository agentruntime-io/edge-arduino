// Command edge-conformance is a local test server for AgentRuntime Edge device clients. It speaks the cloud side of
// the Edge protocol (version 2) on localhost, accepts one test key, and runs the ten checks of the conformance
// checklist (PORTING.md section 4) against the client that connects, printing PASS or FAIL for each. It speaks both
// codecs, JSON v2 and the compact binary codec (codec.go), and by default runs every group once in each.
//
//	go run . -quick -client "../build/host_client --port 8787"    # both codecs, the server starts the client
//	go run . -quick -codec json                  # one pass in JSON; start the client yourself
//	go run .                                     # the full checklist: an hour of soak
//	go run . -reliability -quick                 # the reliability checks RC1-RC10 (reliability.go) instead
//	go run . -compact -quick                     # the codec checks C1-C11 (compact.go) instead
//
// Point the client at ws://<addr>/v1/edge/connect with the key printed at start (or -key).
package main

import (
	"bytes"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"math"
	"net"
	"net/http"
	"os"
	"reflect"
	"regexp"
	"strings"
	"sync"
	"time"

	"github.com/gorilla/websocket"
)

const numChecks = 10

// protoV is the frame version (Edge reliability spec, section 13): every frame carries "v": 2.
const protoV = 2

const (
	maxFrameBytes = 64 * 1024
	eventRate     = 10.0
	eventBurst    = 50.0
	replayRate    = 20.0
	replayBurst   = 50.0
	eventWindow   = 8
	stateInterval = time.Second
	ackDeadline   = 10 * time.Second
)

type config struct {
	addr, key, endpointID, path string
	soak                        time.Duration
	firstWait, eventWait        time.Duration
	revokeWait                  time.Duration
	burstMin                    int
	command, args               string
	tlsCert, tlsKey             string
	provisioningKey             string
	ota                         bool           // run the over-the-air update checks (ota.go) instead of the checklist
	reliability                 bool           // run the reliability checks RC1-RC10 (reliability.go) instead of the checklist
	outage                      time.Duration  // -reliability: how long RC2 keeps the client offline
	mqtt                        bool           // serve MQTT over WebSocket at mqttPath (mqtt.go) instead of the WebSocket path
	mqttTCP                     string         // -mqtt: also a plain MQTT TCP listener on this address (host test client)
	compact                     bool           // run the codec checks C1-C11 (compact.go) instead of the checklist
	codec                       string         // json, compact or both (passes.go); in a pass: the codec it expects
	codecFlag                   bool           // pass --codec to the client (not with an explicit -codec json)
	client                      string         // the client command line the server starts for every pass (passes.go)
	clientLog                   string         // where the started client's output goes
	heartbeat                   int            // seconds: applied whatever the client asks (0: clamp its heartbeat_s)
	hbDefault, hbMin, hbMax     int            // the heartbeat limits (compact protocol spec 5)
	c9Heartbeat                 time.Duration  // -compact: the heartbeat C9 applies (30 s)
	launcher                    clientLauncher // starts and stops the client of a pass (nil: the operator does)
}

func main() {
	var cfg config
	quick := flag.Bool("quick", false, "short run: 5 s heartbeat, 20 s soak, 30 s event wait, 15 s revoke wait")
	flag.StringVar(&cfg.addr, "addr", "127.0.0.1:8787", "listen address")
	flag.StringVar(&cfg.key, "key", "are_ep_conformance_localtest", "the only key accepted")
	flag.StringVar(&cfg.endpointID, "endpoint-id", "ep_conformance", "endpoint id sent in welcome")
	flag.StringVar(&cfg.path, "path", "/v1/edge/connect", "WebSocket path")
	_ = flag.Duration("ping-interval", 0, "ignored: the server no longer pings (the device does; see -heartbeat)")
	flag.DurationVar(&cfg.soak, "soak", time.Hour, "how long the client must stay connected on its own heartbeat (checklist: an hour)")
	flag.DurationVar(&cfg.firstWait, "first-wait", 5*time.Minute, "how long to wait for the client's first attempt")
	flag.DurationVar(&cfg.eventWait, "event-wait", 2*time.Minute, "how long to wait for an event, a state and a burst")
	flag.DurationVar(&cfg.revokeWait, "revoke-wait", 150*time.Second, "how long the client must stay away after revoked")
	flag.IntVar(&cfg.burstMin, "burst-min", 50, "events within one second that count as a burst test")
	flag.StringVar(&cfg.command, "command", "", "resource/command to test (default: the first declared)")
	flag.StringVar(&cfg.args, "args", "", "JSON arguments for -command (default: built from its input schema)")
	flag.StringVar(&cfg.tlsCert, "tls-cert", "", "serve wss:// with this certificate (PEM)")
	flag.StringVar(&cfg.tlsKey, "tls-key", "", "private key for -tls-cert (PEM)")
	flag.StringVar(&cfg.provisioningKey, "provisioning-key", "arp_pk_conformance_localtest",
		"the only provisioning key accepted at POST /v1/edge/provision (it answers -key)")
	flag.BoolVar(&cfg.ota, "ota", false, "run the over-the-air update checks (ota.go) instead of the checklist")
	flag.BoolVar(&cfg.mqtt, "mqtt", false, "serve the protocol over MQTT (MQTT over WebSocket at "+mqttPath+", Edge Phase 4): "+
		"client id = endpoint id, password = -key; MQTT keepalive replaces ping frames")
	flag.StringVar(&cfg.mqttTCP, "mqtt-tcp", "", "with -mqtt: also listen for plain MQTT over TCP on this address (for example 127.0.0.1:8788)")
	flag.BoolVar(&cfg.reliability, "reliability", false, "run the reliability checks RC1-RC10 (reliability spec 12.3) instead of the checklist; "+
		"the client must be started again after it exits (-client does it)")
	flag.DurationVar(&cfg.outage, "outage", 60*time.Minute, "-reliability: how long RC2 keeps the client offline (-quick: 2 minutes)")
	flag.BoolVar(&cfg.compact, "compact", false, "run the codec checks C1-C11 (compact protocol spec 12) instead of the checklist")
	flag.StringVar(&cfg.codec, "codec", "both", "json, compact or both: run every check group once per codec (the client is started again for each)")
	flag.StringVar(&cfg.client, "client", "", "the client command line (space separated, no quoting): the server starts it for every pass, "+
		"adding --codec and the pass's flags, and starts it again whenever it exits with a code other than 0")
	flag.StringVar(&cfg.clientLog, "client-log", "", "with -client: append the client's output to this file (default: a file in the temp directory)")
	flag.IntVar(&cfg.heartbeat, "heartbeat", 0, "seconds: the heartbeat every welcome applies, whatever the client asks (0: its heartbeat_s within the limits; -quick: 5)")
	flag.IntVar(&cfg.hbDefault, "heartbeat-default", 120, "seconds: the heartbeat for a hello without heartbeat_s")
	flag.IntVar(&cfg.hbMin, "heartbeat-min", 30, "seconds: the lowest heartbeat applied")
	flag.IntVar(&cfg.hbMax, "heartbeat-max", 240, "seconds: the highest heartbeat applied")
	flag.Parse()
	cfg.c9Heartbeat = 30 * time.Second
	switch cfg.codec {
	case codecJSON, codecCompact, "both":
	default:
		fmt.Fprintln(os.Stderr, "-codec must be json, compact or both")
		os.Exit(2)
	}
	explicit := map[string]bool{}
	flag.Visit(func(f *flag.Flag) { explicit[f.Name] = true })
	cfg.codecFlag = !(explicit["codec"] && cfg.codec == codecJSON)
	if *quick {
		set := map[string]bool{}
		flag.Visit(func(f *flag.Flag) { set[f.Name] = true })
		def := func(name string, d *time.Duration, v time.Duration) {
			if !set[name] {
				*d = v
			}
		}
		if !set["heartbeat"] {
			cfg.heartbeat = 5
		}
		def("soak", &cfg.soak, 20*time.Second)
		def("event-wait", &cfg.eventWait, 30*time.Second)
		def("revoke-wait", &cfg.revokeWait, 15*time.Second)
		def("outage", &cfg.outage, 2*time.Minute)
	}
	os.Exit(run(cfg))
}

// ---------------------------------------------------------------------------------------------------------------
// Server side: connection attempts and sockets.

type attempt struct {
	at     time.Time
	auth   string
	query  string
	status int // 101 accepted, else the HTTP status sent
}

type server struct {
	cfg     config
	mu      sync.Mutex
	plan    []int
	revoked bool
	// Provisioning (optional): every POST /v1/edge/provision, and whether the endpoint key has connected yet.
	provisions []provisionSeen
	connected  bool
	attempts   chan attempt
	conns      chan *conn
	upgrader   websocket.Upgrader
	fw         *firmwareServer // -ota: the signed image served at /v1/edge/firmware/{id}
	mqtt       *mqttBroker     // -mqtt: the embedded broker behind mqttPath (mqtt.go)
	// -reliability: refuse every attempt with 503 until this time (RC2's outage), and send Retry-After (seconds) with
	// a planned 503 when retryAfterS > 0 (RC9).
	refuseUntil time.Time
	retryAfterS int
	mqttNotes   []string // -mqtt: topics and flags the router would drop the client for
	start       time.Time
	// seq -> command id of every command and recheck item sent (codec.go: answers that name only a seq)
	seqMu  sync.Mutex
	seqIDs map[int64]string
}

func (s *server) noteSeq(seq int64, id string) {
	s.seqMu.Lock()
	defer s.seqMu.Unlock()
	if s.seqIDs == nil {
		s.seqIDs = map[int64]string{}
	}
	s.seqIDs[seq] = id
}

func (s *server) seqID(seq int64) string {
	s.seqMu.Lock()
	defer s.seqMu.Unlock()
	return s.seqIDs[seq]
}

func (s *server) logf(format string, args ...any) {
	fmt.Printf("[%6.1fs] %s\n", time.Since(s.start).Seconds(), fmt.Sprintf(format, args...))
}

// applyHeartbeat is the heartbeat a welcome applies (compact protocol spec 5): -heartbeat when set, else the hello's
// heartbeat_s (0: the default) clamped to the limits.
func (s *server) applyHeartbeat(askedS int64) time.Duration {
	if s.cfg.heartbeat > 0 {
		return time.Duration(s.cfg.heartbeat) * time.Second
	}
	def, lo, hi := s.cfg.hbDefault, s.cfg.hbMin, s.cfg.hbMax
	if def <= 0 {
		def = 120
	}
	if lo <= 0 {
		lo = 30
	}
	if hi <= 0 {
		hi = 240
	}
	if hi < lo {
		hi = lo
	}
	h := def
	if askedS > 0 {
		h = int(askedS)
	}
	return time.Duration(min(max(h, lo), hi)) * time.Second
}

func (s *server) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	if r.URL.Path == provisionPath {
		s.provision(w, r)
		return
	}
	if s.fw != nil && strings.HasPrefix(r.URL.Path, firmwarePath) {
		s.serveFirmware(w, r)
		return
	}
	if s.cfg.mqtt && r.URL.Path == mqttPath && s.mqtt != nil {
		s.mqtt.ServeHTTP(w, r)
		return
	}
	if r.URL.Path != s.cfg.path || s.cfg.mqtt {
		http.NotFound(w, r)
		return
	}
	a := s.decide(attempt{at: time.Now(), auth: r.Header.Get("Authorization"), query: r.URL.RawQuery, status: 101})
	if a.status != 101 {
		s.mu.Lock()
		ra := s.retryAfterS
		s.mu.Unlock()
		if a.status == http.StatusServiceUnavailable && ra > 0 {
			w.Header().Set("Retry-After", fmt.Sprint(ra))
		}
		http.Error(w, http.StatusText(a.status), a.status)
		return
	}
	ws, err := s.upgrader.Upgrade(w, r, nil)
	if err != nil {
		return
	}
	s.mu.Lock()
	s.connected = true
	s.mu.Unlock()
	c := newConn(s, ws)
	s.conns <- c
	c.readLoop()
}

// decide applies the refusal plan, the revoked flag and the key to a connection attempt and records it.
func (s *server) decide(a attempt) attempt {
	s.mu.Lock()
	if len(s.plan) > 0 {
		a.status = s.plan[0]
		s.plan = s.plan[1:]
	} else if a.at.Before(s.refuseUntil) {
		a.status = http.StatusServiceUnavailable
	}
	if s.revoked {
		a.status = http.StatusUnauthorized
	}
	s.mu.Unlock()
	if a.status == 101 && a.auth != "Bearer "+s.cfg.key {
		a.status = http.StatusUnauthorized
	}
	select {
	case s.attempts <- a:
	default:
	}
	return a
}

// ---------------------------------------------------------------------------------------------------------------
// Provisioning (Edge Phase 5): POST /v1/edge/provision trades -provisioning-key and a hardware id for -key, the
// way the router does. Optional: a client that is given its endpoint key never calls it.

const provisionPath = "/v1/edge/provision"

type provisionSeen struct {
	at         time.Time
	hardwareID string
	status     int
	code       string
	inQuery    bool // credentials in the query string
}

var hardwareIDPattern = regexp.MustCompile(`^[A-Za-z0-9:_-]{1,64}$`)

func (s *server) provision(w http.ResponseWriter, r *http.Request) {
	seen := provisionSeen{at: time.Now()}
	q := strings.ToLower(r.URL.RawQuery)
	seen.inQuery = strings.Contains(q, "arp_") || strings.Contains(q, "key") || strings.Contains(q, "token")
	answer := func(status int, body map[string]any) {
		seen.status = status
		if code, ok := body["error"].(string); ok {
			seen.code = code
		}
		s.mu.Lock()
		s.provisions = append(s.provisions, seen)
		s.mu.Unlock()
		w.Header().Set("Content-Type", "application/json")
		w.Header().Set("Cache-Control", "no-store")
		w.WriteHeader(status)
		_ = json.NewEncoder(w).Encode(body)
	}
	if r.Method != http.MethodPost {
		answer(http.StatusMethodNotAllowed, map[string]any{"error": "method_not_allowed", "message": "use POST"})
		return
	}
	if r.Header.Get("Authorization") != "Bearer "+s.cfg.provisioningKey {
		answer(http.StatusUnauthorized, map[string]any{"error": "invalid_provisioning_key", "message": "the provisioning key is not valid"})
		return
	}
	var body struct {
		HardwareID string `json:"hardware_id"`
		Firmware   string `json:"fw"`
		Library    string `json:"lib"`
	}
	raw, _ := io.ReadAll(io.LimitReader(r.Body, 4096))
	if err := json.Unmarshal(raw, &body); err != nil || !hardwareIDPattern.MatchString(body.HardwareID) {
		answer(http.StatusBadRequest, map[string]any{"error": "invalid_hardware_id", "message": "hardware_id must be 1-64 characters of [A-Za-z0-9:_-]"})
		return
	}
	seen.hardwareID = body.HardwareID
	s.mu.Lock()
	connected := s.connected
	s.mu.Unlock()
	if connected {
		// The endpoint key already connected: a second board with this hardware id is a clone until an admin allows it.
		answer(http.StatusConflict, map[string]any{"error": "already_provisioned", "message": "a device with this hardware id is already provisioned"})
		return
	}
	answer(http.StatusCreated, map[string]any{"endpoint_id": s.cfg.endpointID, "key": s.cfg.key, "status": "active",
		"name": "device-" + body.HardwareID})
}

// provisionReport prints the optional provisioning check and returns 1 when the client provisioned wrongly.
func (s *session) provisionReport() int {
	s.srv.mu.Lock()
	seen := append([]provisionSeen(nil), s.srv.provisions...)
	s.srv.mu.Unlock()
	if len(seen) == 0 {
		fmt.Printf(" P. -       Provisioning (optional): the client did not provision\n")
		return 0
	}
	var problems []string
	ok := 0
	for i, p := range seen {
		if p.inQuery {
			problems = append(problems, fmt.Sprintf("request %d carried credentials in the query string", i+1))
		}
		if p.status == http.StatusCreated {
			ok++
		}
	}
	if ok == 0 {
		problems = append(problems, fmt.Sprintf("no provision succeeded (%d refused; last: %d %s)", len(seen), seen[len(seen)-1].status, seen[len(seen)-1].code))
	}
	if ok > 1 {
		problems = append(problems, fmt.Sprintf("provisioned %d times before connecting: the key was not kept", ok))
	}
	if len(problems) > 0 {
		fmt.Printf(" P. FAIL    Provisioning (optional): trades the provisioning key once, then connects with the stored key\n")
		for _, p := range problems {
			fmt.Printf("            %s\n", p)
		}
		return 1
	}
	fmt.Printf(" P. PASS    Provisioning (optional): trades the provisioning key once, then connects with the stored key\n")
	fmt.Printf("            provisioned once as hardware id %s\n", seen[0].hardwareID)
	return 0
}

func (s *server) setPlan(p ...int) {
	s.mu.Lock()
	s.plan = p
	s.mu.Unlock()
}

// ---------------------------------------------------------------------------------------------------------------
// The checks.

type check struct {
	title  string
	ran    bool
	failed bool
	notes  []string
}

func (c *check) fail(format string, args ...any) {
	c.ran = true
	c.failed = true
	c.notes = append(c.notes, fmt.Sprintf(format, args...))
}
func (c *check) note(format string, args ...any) {
	c.ran = true
	c.notes = append(c.notes, fmt.Sprintf(format, args...))
}

type session struct {
	cfg    config
	srv    *server
	start  time.Time
	checks [numChecks + 1]*check
	mu     sync.Mutex

	doc       *document
	accepted  map[string][]string
	helloCaps []byte
	lastHello map[string]json.RawMessage // the last valid hello (under mu)

	// events, state and limits (under mu)
	eventKeys      map[string]bool // record ids stored
	eventsOK       int
	dropReports    int
	healthFrames   int
	replayTokens   float64
	replayTokensAt time.Time
	epoch          int64 // the last session epoch given in a welcome
	seq            int64 // the last command seq
	eventTimes     []time.Time
	duplicates     int
	tokens         float64
	tokensAt       time.Time
	stateAt        map[string]time.Time
	statesOK       int
	states         []stateSeen // every valid state, in arrival order
	commandID      string      // the command of check 4 and its first ack, for check 10
	commandAck     map[string]json.RawMessage
	commandSeq     int64
	commandBoot    int64
	limitIssues    int

	// heartbeat, check 3 (under mu): the connection of the soak and when the soak ran
	soakConn         *conn
	soakFrom, soakTo time.Time
	soakDropped      bool

	// sleep cycle, check 11 (under mu): the first sleep frame and whether its connection closed soon after
	sleepSeen     bool
	sleepFor      int64
	sleepProblem  string
	sleepAt       time.Time
	sleepConn     *conn
	sleepClosedAt time.Time
}

type stateSeen struct {
	at       time.Time
	resource string
	state    json.RawMessage
}

func (s *session) logf(format string, args ...any) {
	fmt.Printf("[%6.1fs] %s\n", time.Since(s.start).Seconds(), fmt.Sprintf(format, args...))
}

// live is one accepted connection with its frames routed by type.
type live struct {
	c       *conn
	hello   chan inFrame
	ack     chan inFrame // acks, and error frames that name a command (device refusals)
	outcome chan inFrame // answers to recheck items
	ota     chan inFrame // ota_status frames (-ota only)
	closed  chan struct{}
	epoch   int64 // the session epoch of this connection's welcome
	boot    int64 // hello.device.boot
}

func (s *session) route(c *conn) *live {
	l := &live{c: c, hello: make(chan inFrame, 4), ack: make(chan inFrame, 64),
		outcome: make(chan inFrame, 64), ota: make(chan inFrame, 64), closed: make(chan struct{})}
	go func() {
		defer close(l.closed)
		defer func() {
			s.mu.Lock()
			if s.sleepConn == c && s.sleepClosedAt.IsZero() {
				s.sleepClosedAt = time.Now()
			}
			s.mu.Unlock()
		}()
		for f := range c.frames {
			if f.codec != codecCompact && len(f.raw) > maxFrameBytes {
				s.limit("frame of %d bytes (limit 64 KB)", len(f.raw))
				_ = c.send(errFrame("frame_too_large", "frames are at most 64 KB", ""))
				continue
			}
			if f.perr != nil {
				_ = c.send(errFrame("invalid_json", "frame is not a JSON object", ""))
				continue
			}
			var v int
			_ = json.Unmarshal(f.m["v"], &v)
			if v != protoV {
				_ = c.send(errFrame("unsupported_version", "v must be 2", ""))
				continue
			}
			switch f.typ {
			case "hello":
				l.hello <- f
			case "ack":
				select {
				case l.ack <- f:
				default:
				}
			case "error":
				// A device refusal names the command (section 2.3): the waiter takes it as the answer.
				if str(f.m["id"]) != "" {
					select {
					case l.ack <- f:
					default:
					}
				}
			case "stage":
				// Journal-tracked commands only; the checklist sends none.
			case "outcome":
				select {
				case l.outcome <- f:
				default:
				}
			case "health":
				s.onHealth(f)
			case "event", "events_dropped":
				s.onEvent(c, f)
			case "state":
				s.onState(c, f)
			case "sleep":
				s.onSleep(c, f)
			default:
				if f.typ == "ota_status" && s.cfg.ota {
					select {
					case l.ota <- f:
					default:
					}
					continue
				}
				_ = c.send(errFrame("unknown_type", "unknown frame type "+f.typ, ""))
				s.logf("refused unknown frame type %q", f.typ)
			}
		}
	}()
	return l
}

func errFrame(code, msg, id string) map[string]any {
	m := map[string]any{"v": protoV, "type": "error", "code": code, "message": msg}
	if id != "" {
		m["id"] = id
	}
	return m
}

func (s *session) limit(format string, args ...any) {
	s.mu.Lock()
	s.limitIssues++
	s.mu.Unlock()
	s.checks[8].fail(format, args...)
	s.logf("LIMIT: "+format, args...)
}

func str(raw json.RawMessage) string {
	var v string
	_ = json.Unmarshal(raw, &v)
	return v
}

// onEvent takes an outbox record (event or drop report): a record id "<generation>.<boot>.<hseq>", the live bucket
// (10/s, burst 50) or the replay bucket (20/s, burst 50), the declarations and the payload schema; then event_ack,
// the way the relay answers after control stored the record. Duplicates (resends) are acked again, stored once.
func (s *session) onEvent(c *conn, f inFrame) {
	id := str(f.m["id"])
	if _, _, _, ok := parseRecordID(id); !ok {
		s.checks[5].fail("%s with id %q: want \"<generation>.<boot>.<hseq>\"", f.typ, id)
		_ = c.send(errFrame("invalid_event_id", "the id must be <generation>.<boot>.<hseq>", id))
		return
	}
	var replay bool
	_ = json.Unmarshal(f.m["replay"], &replay)
	s.mu.Lock()
	over := false
	if replay {
		s.replayTokens = math.Min(replayBurst, s.replayTokens+f.at.Sub(s.replayTokensAt).Seconds()*replayRate)
		s.replayTokensAt = f.at
		over = s.replayTokens < 0.8
		if !over {
			s.replayTokens--
		}
	} else {
		// rate limit: 10/s, burst 50, refilled by arrival time; 0.2 token slack for network jitter
		s.tokens = math.Min(eventBurst, s.tokens+f.at.Sub(s.tokensAt).Seconds()*eventRate)
		s.tokensAt = f.at
		over = s.tokens < 0.8
		if !over {
			s.tokens--
		}
		s.eventTimes = append(s.eventTimes, f.at)
	}
	s.mu.Unlock()
	if over {
		s.limit("record over the rate limit (live 10/s burst 50, replay 20/s burst 50)")
		_ = c.send(map[string]any{"v": protoV, "type": "error", "code": "rate_limited", "message": "over the record rate", "id": id, "retry_after_ms": 1000})
		return
	}
	resource, name := str(f.m["resource"]), str(f.m["event"])
	refuse := func(code string) {
		_ = c.send(map[string]any{"v": protoV, "type": "event_ack", "ids": []string{}, "refused": []map[string]string{{"id": id, "code": code}}})
	}
	r := s.doc.resource(resource)
	switch {
	case r == nil || s.accepted[resource] == nil:
		s.checks[5].fail("%s for resource %q, which is not accepted", f.typ, resource)
		refuse("unknown_resource")
		return
	case r.Events == nil || !hasKey(r.Events, name):
		s.checks[5].fail("%s %q is not declared by %q", f.typ, name, resource)
		refuse("unknown_event")
		return
	}
	if f.typ == "events_dropped" {
		var ranges [][2]int64
		var count int64
		if json.Unmarshal(f.m["ranges"], &ranges) != nil || len(ranges) == 0 || json.Unmarshal(f.m["count"], &count) != nil || count < 1 {
			s.checks[5].fail("events_dropped %s without ranges and count", id)
			refuse("invalid_event")
			return
		}
		s.mu.Lock()
		s.dropReports++
		s.mu.Unlock()
		s.logf("drop report %s: %s/%s %d record(s) %s (%s)", id, resource, name, count, compact(f.m["ranges"]), str(f.m["reason"]))
		_ = c.send(map[string]any{"v": protoV, "type": "event_ack", "ids": []string{id}})
		return
	}
	payload := f.m["payload"]
	if absent(payload) {
		payload = json.RawMessage(`{}`)
	}
	if err := validate(r.compiledEvents[name], payload); err != nil {
		s.checks[5].fail("event %s/%s payload fails payload_schema: %v", resource, name, err)
		refuse("invalid_payload")
		return
	}
	s.mu.Lock()
	dup := s.eventKeys[id]
	if dup {
		s.duplicates++
	} else {
		s.eventKeys[id] = true
		s.eventsOK++
	}
	n := s.eventsOK
	s.mu.Unlock()
	_ = c.send(map[string]any{"v": protoV, "type": "event_ack", "ids": []string{id}})
	if dup {
		s.logf("event %s/%s id %s seen before: acked again, stored once", resource, name, id)
	} else if n <= 3 || n%25 == 0 {
		s.logf("event %s/%s id %s stored and acked (%d so far)", resource, name, id, n)
	}
}

// onHealth notes a storage health frame (section 5.7).
func (s *session) onHealth(f inFrame) {
	var st map[string]json.RawMessage
	if json.Unmarshal(f.m["storage"], &st) != nil {
		s.checks[2].fail("health frame without a storage object")
		return
	}
	s.mu.Lock()
	s.healthFrames++
	s.mu.Unlock()
}

// parseRecordID reads "<generation>.<boot>.<hseq>" (whole numbers, hseq from 1).
func parseRecordID(id string) (gen, boot, hseq int64, ok bool) {
	parts := strings.Split(id, ".")
	if len(parts) != 3 {
		return 0, 0, 0, false
	}
	var n [3]int64
	for i, p := range parts {
		if p == "" || len(p) > 12 || (len(p) > 1 && p[0] == '0') {
			return 0, 0, 0, false
		}
		for _, ch := range p {
			if ch < '0' || ch > '9' {
				return 0, 0, 0, false
			}
			n[i] = n[i]*10 + int64(ch-'0')
		}
	}
	return n[0], n[1], n[2], n[2] >= 1
}

func hasKey[V any](m map[string]V, k string) bool { _, ok := m[k]; return ok }

func (s *session) onState(c *conn, f inFrame) {
	resource := str(f.m["resource"])
	r := s.doc.resource(resource)
	var history bool
	_ = json.Unmarshal(f.m["history"], &history)
	if r == nil || s.accepted[resource] == nil {
		s.checks[6].fail("state for resource %q, which is not accepted", resource)
		_ = c.send(errFrame("unknown_resource", "resource not accepted", str(f.m["id"])))
		return
	}
	if !history {
		var sseq int64
		if json.Unmarshal(f.m["sseq"], &sseq) != nil || sseq < 0 {
			s.checks[6].fail("plain state of %q without sseq (protocol v2)", resource)
		}
	} else if _, _, _, ok := parseRecordID(str(f.m["id"])); !ok {
		s.checks[6].fail("history state of %q without a record id", resource)
		return
	}
	s.mu.Lock()
	last, seen := s.stateAt[resource]
	s.stateAt[resource] = f.at
	s.mu.Unlock()
	if seen && f.at.Sub(last) < stateInterval-100*time.Millisecond && !history {
		s.limit("two state frames for %q %d ms apart (limit 1 per second)", resource, f.at.Sub(last).Milliseconds())
		_ = c.send(errFrame("rate_limited", "at most 1 state update per second per resource", ""))
		return
	}
	if r.compiledState == nil {
		s.checks[6].fail("resource %q sent state but declares no state_schema", resource)
		return
	}
	if err := validate(r.compiledState, f.m["state"]); err != nil {
		s.checks[6].fail("state of %q fails state_schema: %v", resource, err)
		_ = c.send(errFrame("invalid_state", err.Error(), str(f.m["id"])))
		return
	}
	if history {
		_ = c.send(map[string]any{"v": protoV, "type": "event_ack", "ids": []string{str(f.m["id"])}})
	}
	s.mu.Lock()
	s.statesOK++
	n := s.statesOK
	s.states = append(s.states, stateSeen{at: f.at, resource: resource, state: f.m["state"]})
	s.mu.Unlock()
	if n <= 3 {
		s.logf("state of %s accepted: %s", resource, string(f.m["state"]))
	}
}

func (s *session) waitAttempt(d time.Duration) (attempt, bool) {
	select {
	case a := <-s.srv.attempts:
		return a, true
	case <-time.After(d):
		return attempt{}, false
	}
}

func (s *session) waitConn(d time.Duration) (*conn, bool) {
	select {
	case c := <-s.srv.conns:
		return c, true
	case <-time.After(d):
		return nil, false
	}
}

// greet waits for hello on a new connection, validates it (check 2) and answers welcome; extra fields are added
// to the welcome (recheck).
func (s *session) greet(l *live, first bool, extra map[string]any) bool {
	c2 := s.checks[2]
	var h inFrame
	select {
	case h = <-l.hello:
	case <-l.closed:
		if code := l.c.refusedCode(); code != "" {
			c2.fail("hello refused: %s (its profile reference; see PORTING.md section 4)", code)
		} else {
			c2.fail("connection closed before hello")
		}
		return false
	case <-time.After(10 * time.Second):
		c2.fail("no hello within 10 s of connecting")
		return false
	}
	var fw string
	if err := json.Unmarshal(h.m["fw"], &fw); err != nil || fw == "" {
		c2.fail("hello has no fw (firmware version) string")
	}
	if want, got := s.cfg.codec, l.c.codecName(); (want == codecJSON || want == codecCompact) && got != want {
		c2.fail("hello in the %s codec; this pass expects %s (start the client with --codec %s)", got, want, want)
	}
	caps := l.c.capabilities(h.m)
	doc, problems := parseDocument(caps)
	if problems != nil {
		for _, p := range problems {
			c2.fail("capability document: %s", p)
		}
		_ = l.c.send(errFrame("invalid_capabilities", strings.Join(problems, "; "), ""))
		return false
	}
	if first {
		s.doc = doc
		s.accepted = map[string][]string{}
		for _, r := range doc.Resources {
			s.accepted[r.Key] = sortedKeys(r.Commands)
		}
		c2.note("hello from %q with %d resource(s): %s", fw, len(doc.Resources), resourceSummary(doc))
	} else if !bytes.Equal(compact(caps), compact(s.helloCaps)) {
		c2.note("capability document changed on reconnect")
	}
	if first {
		s.helloCaps = compact(caps)
	}
	// Protocol v2: the device block carries the boot counter and the stored generation (section 2.1).
	var dev struct {
		Boot       *int64 `json:"boot"`
		Generation *int64 `json:"generation"`
	}
	if json.Unmarshal(h.m["device"], &dev) != nil || dev.Boot == nil || dev.Generation == nil {
		c2.fail("hello.device has no boot and generation (protocol v2)")
	} else {
		l.boot = *dev.Boot
	}
	s.mu.Lock()
	s.lastHello = h.m
	s.epoch++
	l.epoch = s.epoch
	s.mu.Unlock()
	welcome := map[string]any{"v": protoV, "type": "welcome", "endpoint_id": s.cfg.endpointID, "accepted": s.accepted, "pending": map[string]any{},
		"epoch": l.epoch, "generation": 1, "limits": map[string]any{"events_per_s": eventRate, "event_burst": eventBurst,
			"replay_per_s": replayRate, "replay_burst": replayBurst, "event_window": eventWindow}}
	for k, v := range extra {
		welcome[k] = v
	}
	if err := l.c.send(welcome); err != nil {
		c2.fail("could not send welcome: %v", err)
		return false
	}
	s.logf("hello ok; welcome sent")
	return true
}

func compact(raw []byte) []byte {
	var b bytes.Buffer
	if json.Compact(&b, raw) != nil {
		return raw
	}
	return b.Bytes()
}

func resourceSummary(d *document) string {
	var parts []string
	for _, r := range d.Resources {
		parts = append(parts, fmt.Sprintf("%s (commands %v, events %v, state %v)", r.Key, sortedKeys(r.Commands), sortedKeys(r.Events), !absent(r.StateSchema)))
	}
	return strings.Join(parts, "; ")
}

func newID(prefix string) string {
	b := make([]byte, 6)
	_, _ = rand.Read(b)
	return prefix + hex.EncodeToString(b)
}

// waitAck waits for the ack of one command id.
func waitAck(l *live, id string, d time.Duration) (map[string]json.RawMessage, time.Duration, bool) {
	start := time.Now()
	deadline := time.After(d)
	for {
		select {
		case f := <-l.ack:
			if str(f.m["id"]) == id {
				return f.m, time.Since(start), true
			}
		case <-deadline:
			return nil, 0, false
		case <-l.closed:
			return nil, 0, false
		}
	}
}

func sameJSON(a, b json.RawMessage) bool {
	var x, y any
	if json.Unmarshal(a, &x) != nil || json.Unmarshal(b, &y) != nil {
		return bytes.Equal(a, b)
	}
	return reflect.DeepEqual(x, y)
}

func (s *session) checkCommands(l *live) {
	c := s.checks[4]
	resource, name := "", ""
	if s.cfg.command != "" {
		parts := strings.SplitN(s.cfg.command, "/", 2)
		if len(parts) == 2 {
			resource, name = parts[0], parts[1]
		}
	} else {
		for _, r := range s.doc.Resources {
			if len(r.Commands) > 0 {
				resource, name = r.Key, sortedKeys(r.Commands)[0]
				break
			}
		}
	}
	r := s.doc.resource(resource)
	if r == nil || !hasKey(r.Commands, name) {
		c.fail("no command to test (declare one, or pass -command resource/command)")
		return
	}
	args := json.RawMessage(s.cfg.args)
	if s.cfg.args == "" {
		args = synthesizeArgs(r.Commands[name].InputSchema)
	}
	if err := validate(r.compiledInputs[name], args); err != nil {
		c.fail("arguments %s do not pass the input schema of %s/%s (pass -args): %v", args, resource, name, err)
		return
	}
	id := newID("cmd_")
	seq := s.nextSeq()
	cmd := map[string]any{"v": protoV, "type": "command", "id": id, "seq": seq, "epoch": l.epoch, "resource": resource, "command": name, "args": args, "ttl_ms": 10000}
	s.logf("command %s/%s %s id %s ttl 10 s", resource, name, args, id)
	_ = l.c.send(cmd)
	first, took, ok := waitAck(l, id, ackDeadline)
	if !ok {
		c.fail("no ack for command %s within its ttl_ms (10 s)", id)
		return
	}
	status := str(first["status"])
	if str(first["type"]) != "ack" || (status != "done" && status != "failed") {
		c.fail("answer %s: want an ack with status done or failed", compact(mustJSON(first)))
	}
	c.note("ack %s in %d ms: %s", status, took.Milliseconds(), string(compact(first["result"]))+str(first["error"]))
	s.mu.Lock()
	s.commandID, s.commandAck, s.commandSeq, s.commandBoot = id, first, seq, l.boot
	s.mu.Unlock()

	_ = l.c.send(cmd) // the same id again
	again, _, ok := waitAck(l, id, ackDeadline)
	switch {
	case !ok:
		c.fail("no ack for the repeated id %s", id)
	case str(again["status"]) != status || !sameJSON(again["result"], first["result"]) || str(again["error"]) != str(first["error"]):
		c.fail("repeated id answered differently (%s vs %s): the command ran again", compact(mustJSON(again)), compact(mustJSON(first)))
	case string(again["replayed"]) != "true":
		c.fail("repeated id answered without replayed: true (%s)", compact(mustJSON(again)))
	default:
		c.note("repeated id answered with the stored answer (replayed: true)")
	}

	expID := newID("cmd_")
	_ = l.c.send(map[string]any{"v": protoV, "type": "command", "id": expID, "seq": s.nextSeq(), "epoch": l.epoch, "resource": resource, "command": name, "args": args, "ttl_ms": 0})
	exp, _, ok := waitAck(l, expID, ackDeadline)
	switch {
	case !ok:
		c.fail("no answer for the expired command (ttl_ms 0)")
	case str(exp["type"]) != "error" || str(exp["code"]) != "expired":
		c.fail("expired command (ttl_ms 0) answered %s; want an error frame with code expired and the command id", compact(mustJSON(exp)))
	default:
		c.note("expired command refused (error expired: not executed)")
	}
	staleID := newID("cmd_")
	_ = l.c.send(map[string]any{"v": protoV, "type": "command", "id": staleID, "seq": s.nextSeq(), "epoch": l.epoch + 100, "resource": resource, "command": name, "args": args, "ttl_ms": 10000})
	stale, _, ok := waitAck(l, staleID, ackDeadline)
	switch {
	case !ok:
		c.fail("no answer for a command of another session epoch")
	case str(stale["type"]) != "error" || str(stale["code"]) != "stale_session":
		c.fail("command with another epoch answered %s; want error stale_session", compact(mustJSON(stale)))
	default:
		c.note("command of another session epoch refused (stale_session)")
	}
}

func mustJSON(m map[string]json.RawMessage) []byte {
	b, _ := json.Marshal(m)
	return b
}

func maxPerSecond(times []time.Time) int {
	best := 0
	j := 0
	for i := range times {
		for times[i].Sub(times[j]) >= time.Second {
			j++
		}
		if i-j+1 > best {
			best = i - j + 1
		}
	}
	return best
}

func gapsNote(gaps []time.Duration) string {
	var p []string
	for _, g := range gaps {
		p = append(p, fmt.Sprintf("%.2f s", g.Seconds()))
	}
	return strings.Join(p, ", ")
}

// checkBackoff checks retry gaps: never under 1 s, roughly doubling, never over 60 s.
func checkBackoff(c *check, gaps []time.Duration) {
	for i, g := range gaps {
		min := time.Duration(float64(time.Second)*math.Pow(2, float64(i))) * 9 / 10
		if min > 54*time.Second {
			min = 27 * time.Second
		}
		if g < min {
			c.fail("retry %d came after %.2f s; want at least %.1f s (exponential backoff from 1 s)", i+1, g.Seconds(), min.Seconds())
		}
		if g > 61*time.Second {
			c.fail("retry %d came after %.2f s; the backoff is capped at 60 s", i+1, g.Seconds())
		}
	}
}

func newSession(cfg config) *session {
	s := &session{cfg: cfg, start: time.Now(), eventKeys: map[string]bool{}, stateAt: map[string]time.Time{}, tokens: eventBurst,
		replayTokens: replayBurst, replayTokensAt: time.Now()}
	titles := []string{"",
		"Connects with the key in the header; a refused key is not retried fast",
		"Sends hello with a capability document that passes validation",
		"Pings when it hears nothing for the heartbeat (welcome.heartbeat_s) and stays connected for the whole soak",
		"Acks a command within ttl_ms; replays a repeated id; refuses expired and other-epoch commands",
		"Sends events with unique record ids and keeps them until event_ack",
		"Sends state that passes its state_schema",
		"Reconnects with backoff and jitter after a drop; stops after close revoked",
		"Stays within every limit under a burst test",
		"Applies a desired state and reports it",
		"Answers every welcome.recheck item with an outcome (remembered, not_executed, forgotten)",
	}
	if cfg.mqtt {
		titles[3] = "Stays connected through MQTT keepalive for the whole soak (no ping frames over MQTT)"
	}
	for i := 1; i <= numChecks; i++ {
		s.checks[i] = &check{title: titles[i]}
	}
	s.srv = &server{cfg: cfg, attempts: make(chan attempt, 64), conns: make(chan *conn, 4), start: s.start}
	return s
}

// execute serves on ln and runs the checks; it returns 0 when all of them pass.
func (s *session) execute(ln net.Listener) (code int) {
	cfg, srv := s.cfg, s.srv
	stop := s.serve(ln)
	defer stop()
	scheme := "ws"
	if cfg.tlsCert != "" {
		scheme = "wss"
	}
	if cfg.mqtt {
		b, err := newMQTTBroker(srv)
		if err != nil {
			fmt.Fprintln(os.Stderr, "mqtt:", err)
			return 2
		}
		defer b.close()
		srv.mqtt = b
		fmt.Printf("Edge conformance server (MQTT)\n  URL: %s://%s%s  (MQTT over WebSocket, subprotocol mqtt)\n  client id: %s  password: %s\n  topics: %s, %s\n  soak %s on MQTT keepalive\n\nStart the client now.\n\n",
			scheme, ln.Addr(), mqttPath, cfg.endpointID, cfg.key, upTopic(cfg.endpointID), downTopic(cfg.endpointID), cfg.soak)
	} else {
		fmt.Printf("Edge conformance server%s\n  URL: %s://%s%s\n  key: %s\n  soak %s; the client pings (heartbeat %s)\n\nStart the client now.\n\n",
			s.codecTitle(), scheme, ln.Addr(), cfg.path, cfg.key, cfg.soak, s.heartbeatTitle())
	}
	s.startClient()

	defer func() {
		if s.report() > 0 {
			code = 1
		}
	}()

	// 1. Key in the header; two refusals (401) must be retried with backoff, not in a tight loop.
	c1 := s.checks[1]
	srv.setPlan(401, 401)
	var atts []attempt
	for i := 0; i < 3; i++ {
		wait := 70 * time.Second
		if i == 0 {
			wait = cfg.firstWait
		}
		a, ok := s.waitAttempt(wait)
		if !ok {
			c1.fail("connection attempt %d did not come within %s", i+1, wait)
			return 1
		}
		s.logf("attempt %d: HTTP %d", i+1, a.status)
		atts = append(atts, a)
	}
	for i, a := range atts {
		if a.auth != "Bearer "+cfg.key {
			c1.fail("attempt %d: Authorization header is %q, want \"Bearer <key>\"", i+1, redact(a.auth))
		}
		if strings.Contains(a.query, cfg.key) || strings.Contains(strings.ToLower(a.query), "key") || strings.Contains(strings.ToLower(a.query), "token") {
			c1.fail("attempt %d: credentials in the query string (%q)", i+1, redact(a.query))
		}
	}
	gaps1 := []time.Duration{atts[1].at.Sub(atts[0].at), atts[2].at.Sub(atts[1].at)}
	checkBackoff(c1, gaps1)
	c1.note("after two 401s the client retried after %s", gapsNote(gaps1))
	if atts[2].status != 101 {
		c1.fail("third attempt refused: the key does not match -key")
		return 1
	}
	conn1, ok := s.waitConn(5 * time.Second)
	if !ok {
		c1.fail("WebSocket upgrade did not complete")
		return 1
	}
	l := s.route(conn1)

	// 2. hello and welcome.
	if !s.greet(l, true, nil) {
		return 1
	}
	s.mu.Lock()
	s.tokensAt = time.Now()
	s.mu.Unlock()
	welcomeAt := time.Now()
	s.mu.Lock()
	s.soakConn, s.soakFrom = conn1, welcomeAt // the server sends no pings: the client pings when it hears nothing for H
	s.mu.Unlock()

	// 4. Commands.
	s.checkCommands(l)

	// 9. Desired state.
	s.checkDesired(l)

	// 5, 6, 8. Events, state and a burst: wait until seen or event-wait passes.
	s.logf("waiting up to %s for an event, a state report and a burst of %d events (the example sketch bursts when you type b)", cfg.eventWait, cfg.burstMin)
	deadline := time.Now().Add(cfg.eventWait)
	for time.Now().Before(deadline) {
		s.mu.Lock()
		done := s.eventsOK > 0 && s.statesOK > 0 && maxPerSecond(s.eventTimes) >= cfg.burstMin
		s.mu.Unlock()
		if done {
			break
		}
		time.Sleep(200 * time.Millisecond)
	}

	// 3. Soak: the client pings when it has heard nothing for the heartbeat; the server answers pong and stays quiet.
	if rest := cfg.soak - time.Since(welcomeAt); rest > 0 {
		if cfg.mqtt {
			s.logf("soak: staying connected through MQTT keepalive for another %s", rest.Round(time.Second))
		} else {
			s.logf("soak: quiet for another %s; the client must ping after every %s without a frame", rest.Round(time.Second), conn1.appliedHeartbeat())
		}
		select {
		case <-time.After(rest):
		case <-l.closed:
			s.mu.Lock()
			s.soakDropped = true
			s.mu.Unlock()
			s.checks[3].fail("connection dropped during the soak")
		}
	}
	s.mu.Lock()
	s.soakTo = time.Now()
	s.mu.Unlock()

	// 7. Drop the connection; refuse twice with 503; the client must back off, then reconnect.
	c7 := s.checks[7]
	srv.setPlan(503, 503)
	dropAt := time.Now()
	conn1.kill()
	s.logf("dropped the connection (no close frame); refusing the next two attempts with 503")
	var times []time.Time
	for i := 0; i < 3; i++ {
		a, ok := s.waitAttempt(70 * time.Second)
		if !ok {
			c7.fail("reconnect attempt %d did not come within 70 s", i+1)
			return 1
		}
		s.logf("reconnect attempt %d: HTTP %d", i+1, a.status)
		times = append(times, a.at)
	}
	gaps7 := []time.Duration{times[0].Sub(dropAt), times[1].Sub(times[0]), times[2].Sub(times[1])}
	checkBackoff(c7, gaps7)
	c7.note("reconnect gaps after the drop: %s", gapsNote(gaps7))
	if noJitter(append(gaps1, gaps7...)) {
		c7.fail("every retry gap is a whole power of two seconds: no jitter")
	}
	conn2, ok := s.waitConn(5 * time.Second)
	if !ok {
		c7.fail("reconnect upgrade did not complete")
		return 1
	}
	l2 := s.route(conn2)
	// 10. The welcome after the reconnect asks about check 4's command (which the client must remember) and an id it
	// never saw (which it must not answer).
	s.mu.Lock()
	cmdID, cmdAck, cmdSeq, cmdBoot := s.commandID, s.commandAck, s.commandSeq, s.commandBoot
	s.mu.Unlock()
	unknownID, oldGenID := newID("cmd_"), newID("cmd_")
	var recheck map[string]any
	if cmdID != "" {
		item := func(id string, seq, gen int64) map[string]any {
			return map[string]any{"id": id, "seq": seq, "generation": gen, "boot": cmdBoot, "tracking": "volatile"}
		}
		// A compact device answers by seq alone, so the item of another generation gets a seq of its own there; the
		// device checks the generation first either way (reliability spec 4.5).
		oldGenSeq := cmdSeq
		if conn2.waitCodec(10*time.Second) == codecCompact {
			oldGenSeq = s.nextSeq() + 2000
		}
		recheck = map[string]any{"recheck": []any{item(unknownID, s.nextSeq()+1000, 1), item(cmdID, cmdSeq, 1), item(oldGenID, oldGenSeq, 99)}}
	}
	if !s.greet(l2, false, recheck) {
		c7.fail("no valid hello after reconnecting")
		return 1
	}
	s.checkRecheck(l2, cmdID, unknownID, oldGenID, cmdAck)
	time.Sleep(1500 * time.Millisecond) // let the resent state arrive

	// 7b. close revoked: the client must not come back.
	srv.mu.Lock()
	srv.revoked = true
	srv.mu.Unlock()
	_ = conn2.send(map[string]any{"v": protoV, "type": "close", "reason": "revoked"})
	time.Sleep(200 * time.Millisecond)
	conn2.closeRevoked()
	revokedAt := time.Now()
	s.logf("sent close revoked; watching for %s that the client stays away", cfg.revokeWait)
	if a, ok := s.waitAttempt(cfg.revokeWait); ok {
		c7.fail("client reconnected %.1f s after close revoked", a.at.Sub(revokedAt).Seconds())
	} else {
		c7.note("no attempt for %s after close revoked", cfg.revokeWait)
	}
	return 0
}

func noJitter(gaps []time.Duration) bool {
	for _, g := range gaps {
		ms := float64(g.Milliseconds())
		k := math.Round(math.Log2(ms / 1000))
		if math.Abs(ms-1000*math.Pow(2, k)) > 30 {
			return false
		}
	}
	return true
}

func redact(s string) string {
	if len(s) > 16 {
		return s[:16] + "…"
	}
	return s
}

func (s *session) report() int {
	s.mu.Lock()
	// 3: the heartbeat
	c3 := s.checks[3]
	if s.cfg.mqtt {
		c3.note("MQTT: no ping frames; the connection stayed up through the soak on MQTT keepalive")
	} else if s.soakConn == nil || s.soakTo.IsZero() {
		c3.fail("not run: the run ended before the soak")
	} else if !s.soakDropped {
		judgeHeartbeat(c3, s.soakConn, s.soakFrom, s.soakTo)
	}
	// 5: events
	c5 := s.checks[5]
	if s.eventsOK == 0 {
		c5.fail("no valid event received")
	} else {
		c5.note("%d events with unique ids stored and acked, %d resends acked again, %d drop reports", s.eventsOK, s.duplicates, s.dropReports)
	}
	// 6: state
	c6 := s.checks[6]
	if s.statesOK == 0 {
		c6.fail("no valid state received")
	} else {
		c6.note("%d state reports passed state_schema", s.statesOK)
	}
	// 8: limits and burst
	c8 := s.checks[8]
	burst := maxPerSecond(s.eventTimes)
	if burst < s.cfg.burstMin {
		c8.fail("no burst seen: at most %d events in one second (want %d or more, sent as fast as the client allows)", burst, s.cfg.burstMin)
	} else if s.limitIssues == 0 {
		c8.note("burst of %d events in one second, all within the limits", burst)
	}
	s.mu.Unlock()

	fmt.Printf("\nEdge conformance results\n")
	failed := 0
	for i := 1; i <= numChecks; i++ {
		c := s.checks[i]
		res := "PASS"
		if !c.ran {
			res = "NOT RUN"
			failed++
		} else if c.failed {
			res = "FAIL"
			failed++
		}
		fmt.Printf("%2d. %-7s %s\n", i, res, c.title)
		for _, n := range c.notes {
			fmt.Printf("            %s\n", n)
		}
	}
	s.sleepReport()
	failed += s.provisionReport()
	if failed == 0 {
		fmt.Printf("\nAll %d checks passed.\n", numChecks)
	} else {
		fmt.Printf("\n%d of %d checks did not pass.\n", failed, numChecks)
	}
	return failed
}

// checkDesired (check 9) sends a desired frame for the first resource with a state_schema property and waits for a
// state report that carries the desired value. The value differs from the last reported one where it can (a boolean
// is flipped), so a report sent for another reason does not pass by chance.
func (s *session) checkDesired(l *live) {
	c := s.checks[9]
	var r *resourceDoc
	var prop string
	var propSchema map[string]any
	for i := range s.doc.Resources {
		cand := &s.doc.Resources[i]
		if cand.compiledState == nil || s.accepted[cand.Key] == nil {
			continue
		}
		var schema map[string]any
		_ = json.Unmarshal(cand.StateSchema, &schema)
		props, _ := schema["properties"].(map[string]any)
		for _, k := range sortedKeys(props) {
			if ps, ok := props[k].(map[string]any); ok {
				r, prop, propSchema = cand, k, ps
				break
			}
		}
		if r != nil {
			break
		}
	}
	if r == nil {
		c.note("skipped: no accepted resource declares a state_schema with properties")
		return
	}
	value := synth(propSchema, 0)
	s.mu.Lock()
	for i := len(s.states) - 1; i >= 0; i-- {
		if s.states[i].resource != r.Key {
			continue
		}
		var last map[string]any
		if json.Unmarshal(s.states[i].state, &last) == nil {
			if b, ok := last[prop].(bool); ok {
				value = !b
			}
		}
		break
	}
	s.mu.Unlock()
	desired := map[string]any{prop: value}
	raw, _ := json.Marshal(desired)
	if err := validate(r.compiledState, raw); err != nil {
		c.note("skipped: cannot build a valid desired state for %s.%s (%v)", r.Key, prop, err)
		return
	}
	sentAt := time.Now()
	s.logf("desired %s %s", r.Key, raw)
	if err := l.c.send(map[string]any{"v": protoV, "type": "desired", "resource": r.Key, "state": json.RawMessage(raw)}); err != nil {
		c.fail("could not send the desired frame: %v", err)
		return
	}
	deadline := time.Now().Add(10 * time.Second)
	for time.Now().Before(deadline) {
		s.mu.Lock()
		for _, st := range s.states {
			if st.resource != r.Key || st.at.Before(sentAt) {
				continue
			}
			var got map[string]any
			if json.Unmarshal(st.state, &got) == nil && reflect.DeepEqual(got[prop], value) {
				s.mu.Unlock()
				c.note("desired %s %s applied; state reported %d ms later: %s", r.Key, raw, st.at.Sub(sentAt).Milliseconds(), compact(st.state))
				return
			}
		}
		s.mu.Unlock()
		select {
		case <-l.closed:
			c.fail("connection closed while waiting for the state after a desired frame")
			return
		case <-time.After(100 * time.Millisecond):
		}
	}
	c.fail("no state with %s = %v within 10 s of the desired frame %s (apply it, then report the state)", prop, value, raw)
}

// checkRecheck (check 10): the welcome after a reconnect listed check 4's command, an id the client never saw (with
// a seq above any it saw this boot) and an id of another generation. Every item gets an outcome (section 4.5): the
// first the same answer as before (without running it again), the second not_executed, the third forgotten.
func (s *session) checkRecheck(l *live, cmdID, unknownID, oldGenID string, first map[string]json.RawMessage) {
	c := s.checks[10]
	if cmdID == "" {
		c.fail("not run: check 4 sent no command")
		return
	}
	got := map[string]map[string]json.RawMessage{}
	deadline := time.After(5 * time.Second)
	for len(got) < 3 {
		select {
		case f := <-l.outcome:
			got[str(f.m["id"])] = f.m
			continue
		case <-deadline:
		case <-l.closed:
		}
		break
	}
	if o, ok := got[cmdID]; !ok {
		c.fail("no outcome for rechecked command %s within 5 s of welcome", cmdID)
	} else if str(o["status"]) != str(first["status"]) || !sameJSON(o["result"], first["result"]) || str(o["error"]) != str(first["error"]) {
		c.fail("rechecked %s answered %s; first answer was %s", cmdID, compact(mustJSON(o)), compact(mustJSON(first)))
	} else {
		c.note("rechecked command answered from memory: outcome %s", str(o["status"]))
	}
	if o, ok := got[unknownID]; !ok {
		c.fail("no outcome for an id it never saw: a device must answer every item (not_executed or forgotten)")
	} else if str(o["status"]) != "not_executed" {
		c.fail("an id it never saw (seq above any seen this boot) answered %s; want not_executed", str(o["status"]))
	} else {
		c.note("an id it never saw answered not_executed (proof it never ran)")
	}
	if o, ok := got[oldGenID]; !ok {
		c.fail("no outcome for an item of another generation")
	} else if str(o["status"]) != "forgotten" {
		c.fail("an item of another generation answered %s; want forgotten", str(o["status"]))
	} else {
		c.note("an item of another generation answered forgotten")
	}
}

func (s *session) nextSeq() int64 {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.seq++
	return s.seq
}

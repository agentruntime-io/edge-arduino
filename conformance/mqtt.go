package main

// -mqtt: the checklist over MQTT (Edge Phase 4), the way the router serves it: an embedded broker (mochi-mqtt, the
// router's broker library) behind MQTT over WebSocket at mqttPath. CONNECT: client id = -endpoint-id, password =
// -key; the device publishes frames on edge/v1/{endpoint_id}/up and subscribes to /down. The checks are the same;
// check 3 is "stays connected through MQTT keepalive" (no ping frames), and refusals are CONNACK codes (401 = "not
// authorized", 503 = "server unavailable").

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"log/slog"
	"net"
	"net/http"
	"sync"
	"time"

	"github.com/gorilla/websocket"
	mqtt "github.com/mochi-mqtt/server/v2"
	"github.com/mochi-mqtt/server/v2/listeners"
	"github.com/mochi-mqtt/server/v2/packets"
)

const (
	mqttPath       = "/v1/edge/mqtt"
	mqttListenerID = "conformance-ws"
)

func upTopic(endpointID string) string   { return "edge/v1/" + endpointID + "/up" }
func downTopic(endpointID string) string { return "edge/v1/" + endpointID + "/down" }

type mqttBroker struct {
	srv *server
	mq  *mqtt.Server
	ws  *mqttWSListener

	mu    sync.Mutex
	conns map[*mqtt.Client]*conn
}

func newMQTTBroker(srv *server) (*mqttBroker, error) {
	caps := mqtt.NewDefaultServerCapabilities()
	caps.MaximumPacketSize = 66 * 1024
	caps.MaximumQos = 1
	caps.RetainAvailable = 0
	caps.WildcardSubAvailable = 0
	caps.SharedSubAvailable = 0
	caps.MinimumProtocolVersion = 4
	mq := mqtt.New(&mqtt.Options{Capabilities: caps, SysTopicResendInterval: 3600,
		Logger: slog.New(slog.NewTextHandler(io.Discard, nil))})
	b := &mqttBroker{srv: srv, mq: mq, conns: map[*mqtt.Client]*conn{}}
	if err := mq.AddHook(&mqttHook{b: b}, nil); err != nil {
		return nil, err
	}
	b.ws = &mqttWSListener{stop: make(chan struct{}), upgrader: websocket.Upgrader{Subprotocols: []string{"mqtt"},
		CheckOrigin: func(*http.Request) bool { return true }}}
	if err := mq.AddListener(b.ws); err != nil {
		return nil, err
	}
	if srv.cfg.mqttTCP != "" {
		if err := mq.AddListener(listeners.NewTCP(listeners.Config{ID: "conformance-tcp", Address: srv.cfg.mqttTCP})); err != nil {
			return nil, err
		}
	}
	return b, mq.Serve()
}

func (b *mqttBroker) close()                                           { _ = b.mq.Close() }
func (b *mqttBroker) ServeHTTP(w http.ResponseWriter, r *http.Request) { b.ws.ServeHTTP(w, r) }

func (b *mqttBroker) connOf(cl *mqtt.Client) *conn {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.conns[cl]
}

// publish writes one QoS 1 frame on the client's down topic, to that client only.
func (b *mqttBroker) publish(cl *mqtt.Client, payload []byte) error {
	if cl.Closed() {
		return errors.New("mqtt: client gone")
	}
	id, err := cl.NextPacketID()
	if err != nil {
		return err
	}
	pk := packets.Packet{FixedHeader: packets.FixedHeader{Type: packets.Publish, Qos: 1}, TopicName: downTopic(cl.ID),
		Payload: payload, PacketID: uint16(id), Created: time.Now().Unix()}
	cl.State.Inflight.Set(pk)
	if err := cl.WritePacket(pk); err != nil {
		cl.State.Inflight.Delete(pk.PacketID)
		return err
	}
	return nil
}

type mqttHook struct {
	mqtt.HookBase
	b *mqttBroker
}

func (h *mqttHook) ID() string { return "edge-conformance" }

func (h *mqttHook) Provides(b byte) bool {
	return bytes.Contains([]byte{mqtt.OnConnect, mqtt.OnConnectAuthenticate, mqtt.OnSessionEstablished, mqtt.OnDisconnect,
		mqtt.OnACLCheck, mqtt.OnPacketRead, mqtt.OnPublish}, []byte{b})
}

// OnConnect records the attempt (the key travels as the password, never in the URL) and applies the refusal plan.
func (h *mqttHook) OnConnect(cl *mqtt.Client, pk packets.Packet) error {
	srv := h.b.srv
	a := attempt{at: time.Now(), status: 101}
	if pk.Connect.PasswordFlag {
		a.auth = "Bearer " + string(pk.Connect.Password)
	}
	if a.status == 101 && cl.ID != srv.cfg.endpointID {
		a.auth = "client id " + cl.ID // shows as a wrong header in check 1
	}
	a = srv.decide(a)
	if a.status == 101 {
		return nil
	}
	code := packets.ErrBadUsernameOrPassword // 3.1.1: 5 "not authorized"
	if cl.Properties.ProtocolVersion >= 5 {
		code = packets.ErrNotAuthorized
	}
	if a.status == http.StatusServiceUnavailable {
		code = packets.ErrServerUnavailable
	}
	_ = h.b.mq.SendConnack(cl, code, false, nil)
	return code
}

func (h *mqttHook) OnConnectAuthenticate(*mqtt.Client, packets.Packet) bool { return true }

func (h *mqttHook) OnSessionEstablished(cl *mqtt.Client, _ packets.Packet) {
	c := newConn(h.b.srv, nil)
	c.sendFn = func(b []byte) error { return h.b.publish(cl, b) }
	c.killFn = func() { cl.Stop(errors.New("dropped by the conformance server")) }
	h.b.mu.Lock()
	h.b.conns[cl] = c
	h.b.mu.Unlock()
	srv := h.b.srv
	srv.mu.Lock()
	srv.connected = true
	srv.mu.Unlock()
	srv.conns <- c
}

func (h *mqttHook) OnDisconnect(cl *mqtt.Client, _ error, _ bool) {
	h.b.mu.Lock()
	c := h.b.conns[cl]
	delete(h.b.conns, cl)
	h.b.mu.Unlock()
	if c != nil {
		close(c.frames)
		c.finish()
	}
}

func (h *mqttHook) OnACLCheck(cl *mqtt.Client, topic string, write bool) bool {
	if write {
		return topic == upTopic(cl.ID)
	}
	return topic == downTopic(cl.ID)
}

// OnPacketRead drops a client that publishes on another topic, subscribes to anything but its down topic or
// publishes retained, as the router does with MQTT 3.1.1 clients.
func (h *mqttHook) OnPacketRead(cl *mqtt.Client, pk packets.Packet) (packets.Packet, error) {
	switch pk.FixedHeader.Type {
	case packets.Publish:
		if pk.FixedHeader.Retain || pk.TopicName != upTopic(cl.ID) {
			h.b.srv.noteMQTT(fmt.Sprintf("client published on %q (retain %v): the router drops it", pk.TopicName, pk.FixedHeader.Retain))
			return pk, packets.ErrRejectPacket
		}
	case packets.Subscribe:
		for _, f := range pk.Filters {
			if f.Filter != downTopic(cl.ID) {
				h.b.srv.noteMQTT(fmt.Sprintf("client subscribed to %q: the router drops it", f.Filter))
				return pk, packets.ErrRejectPacket
			}
		}
	}
	return pk, nil
}

func (h *mqttHook) OnPublish(cl *mqtt.Client, pk packets.Packet) (packets.Packet, error) {
	c := h.b.connOf(cl)
	if c == nil {
		return pk, packets.ErrRejectPacket
	}
	// One frame per payload; the first up payload picks the codec ('{' JSON, 0x01 compact; compact spec 4).
	payload := append([]byte(nil), pk.Payload...)
	c.deliver(payload, textFirst(payload), time.Now())
	return pk, packets.CodeSuccessIgnore
}

// noteMQTT records a protocol problem under check 2 (the client misbehaved on the wire).
func (s *server) noteMQTT(msg string) {
	s.mu.Lock()
	s.mqttNotes = append(s.mqttNotes, msg)
	s.mu.Unlock()
}

// ---------------------------------------------------------------------------------------------------------------
// MQTT over WebSocket on the conformance server's own listener.

type mqttWSListener struct {
	upgrader  websocket.Upgrader
	mu        sync.RWMutex
	establish listeners.EstablishFn
	stop      chan struct{}
	stopped   bool
}

func (l *mqttWSListener) ID() string              { return mqttListenerID }
func (l *mqttWSListener) Address() string         { return mqttPath }
func (l *mqttWSListener) Protocol() string        { return "ws" }
func (l *mqttWSListener) Init(*slog.Logger) error { return nil }
func (l *mqttWSListener) Serve(e listeners.EstablishFn) {
	l.mu.Lock()
	l.establish = e
	l.mu.Unlock()
	<-l.stop
}

func (l *mqttWSListener) Close(closeClients listeners.CloseFn) {
	l.mu.Lock()
	if !l.stopped {
		l.stopped = true
		close(l.stop)
	}
	l.mu.Unlock()
	closeClients(mqttListenerID)
}

func (l *mqttWSListener) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	l.mu.RLock()
	establish := l.establish
	l.mu.RUnlock()
	if establish == nil {
		http.Error(w, "broker not ready", http.StatusServiceUnavailable)
		return
	}
	c, err := l.upgrader.Upgrade(w, r, nil)
	if err != nil {
		return
	}
	defer c.Close()
	_ = establish(mqttListenerID, &wsStream{Conn: c.UnderlyingConn(), c: c})
}

// wsStream is a WebSocket as the byte stream MQTT expects.
type wsStream struct {
	net.Conn
	c *websocket.Conn
	r io.Reader
}

func (s *wsStream) Read(p []byte) (int, error) {
	for {
		if s.r == nil {
			op, r, err := s.c.NextReader()
			if err != nil {
				return 0, err
			}
			if op != websocket.BinaryMessage {
				return 0, errors.New("MQTT over WebSocket uses binary messages")
			}
			s.r = r
		}
		n, err := s.r.Read(p)
		if errors.Is(err, io.EOF) {
			s.r = nil
			if n == 0 {
				continue
			}
			err = nil
		}
		return n, err
	}
}

func (s *wsStream) Write(p []byte) (int, error) {
	if err := s.c.WriteMessage(websocket.BinaryMessage, p); err != nil {
		return 0, err
	}
	return len(p), nil
}

func (s *wsStream) Close() error { return s.c.Close() }

// ---------------------------------------------------------------------------------------------------------------
// Check 11 (both modes, optional): the sleep cycle. A client that sends {"v":2,"type":"sleep","for_s":N} must use a
// whole number of seconds from 1 to 7 days and close the connection within 5 s. A client that never sleeps skips it.

const maxSleepSeconds = 7 * 24 * 3600

func (s *session) onSleep(c *conn, f inFrame) {
	var forS int64
	err := json.Unmarshal(f.m["for_s"], &forS)
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.sleepSeen {
		return
	}
	s.sleepSeen, s.sleepAt, s.sleepConn, s.sleepFor = true, f.at, c, forS
	if err != nil || forS < 1 || forS > maxSleepSeconds {
		s.sleepProblem = fmt.Sprintf("for_s is %s; want a whole number of seconds from 1 to %d", string(f.m["for_s"]), maxSleepSeconds)
	}
	s.logf("client goes to sleep for %s s", string(f.m["for_s"]))
}

func (s *session) sleepReport() {
	s.mu.Lock()
	seen, problem, at, closedAt, forS := s.sleepSeen, s.sleepProblem, s.sleepAt, s.sleepClosedAt, s.sleepFor
	s.mu.Unlock()
	s.srv.mu.Lock()
	notes := append([]string(nil), s.srv.mqttNotes...)
	s.srv.mu.Unlock()
	const title = "Sleep cycle: a valid sleep frame, then the client hangs up (optional)"
	switch {
	case !seen:
		fmt.Printf("11. SKIP    %s\n            the client sent no sleep frame\n", title)
	case problem != "":
		fmt.Printf("11. FAIL    %s\n            %s\n", title, problem)
	case closedAt.IsZero() || closedAt.Sub(at) > 5*time.Second:
		fmt.Printf("11. FAIL    %s\n            the connection stayed open more than 5 s after the sleep frame\n", title)
	default:
		fmt.Printf("11. PASS    %s\n            slept for %d s, hung up %d ms after the frame\n", title, forS, closedAt.Sub(at).Milliseconds())
	}
	for _, n := range notes {
		fmt.Printf("    MQTT: %s\n", n)
	}
}

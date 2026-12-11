package main

import (
	"bufio"
	"bytes"
	"encoding/json"
	"io"
	"net"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	"github.com/gorilla/websocket"
	"github.com/mochi-mqtt/server/v2/packets"
)

// A minimal MQTT 3.1.1 client over WebSocket on mochi's packet codec.
type testMQTT struct {
	t    *testing.T
	conn net.Conn
	r    *bufio.Reader
}

func dialTestMQTT(t *testing.T, ts *httptest.Server) *testMQTT {
	t.Helper()
	d := websocket.Dialer{Subprotocols: []string{"mqtt"}}
	c, _, err := d.Dial("ws"+strings.TrimPrefix(ts.URL, "http")+mqttPath, nil)
	if err != nil {
		t.Fatalf("dial: %v", err)
	}
	conn := &wsStream{Conn: c.UnderlyingConn(), c: c}
	t.Cleanup(func() { _ = conn.Close() })
	return &testMQTT{t: t, conn: conn, r: bufio.NewReader(conn)}
}

func (m *testMQTT) send(pk packets.Packet) {
	pk.ProtocolVersion = 4
	var buf bytes.Buffer
	switch pk.FixedHeader.Type {
	case packets.Connect:
		_ = pk.ConnectEncode(&buf)
	case packets.Subscribe:
		_ = pk.SubscribeEncode(&buf)
	case packets.Publish:
		_ = pk.PublishEncode(&buf)
	case packets.Puback:
		_ = pk.PubackEncode(&buf)
	}
	if _, err := m.conn.Write(buf.Bytes()); err != nil {
		m.t.Fatalf("write: %v", err)
	}
}

func (m *testMQTT) read() (packets.Packet, error) {
	_ = m.conn.SetReadDeadline(time.Now().Add(5 * time.Second))
	hb, err := m.r.ReadByte()
	if err != nil {
		return packets.Packet{}, err
	}
	var fh packets.FixedHeader
	if err := fh.Decode(hb); err != nil {
		return packets.Packet{}, err
	}
	n, _, err := packets.DecodeLength(m.r)
	if err != nil {
		return packets.Packet{}, err
	}
	fh.Remaining = n
	body := make([]byte, n)
	if _, err := io.ReadFull(m.r, body); err != nil {
		return packets.Packet{}, err
	}
	pk := packets.Packet{FixedHeader: fh, ProtocolVersion: 4}
	switch fh.Type {
	case packets.Connack:
		err = pk.ConnackDecode(body)
	case packets.Suback:
		err = pk.SubackDecode(body)
	case packets.Publish:
		err = pk.PublishDecode(body)
	case packets.Puback:
		err = pk.PubackDecode(body)
	}
	return pk, err
}

func (m *testMQTT) expect(typ byte) packets.Packet {
	m.t.Helper()
	for {
		pk, err := m.read()
		if err != nil {
			m.t.Fatalf("waiting for packet type %d: %v", typ, err)
		}
		if pk.FixedHeader.Type == typ {
			return pk
		}
	}
}

func (m *testMQTT) connect(clientID, password string) packets.Packet {
	pk := packets.Packet{FixedHeader: packets.FixedHeader{Type: packets.Connect}}
	pk.Connect.ProtocolName = []byte("MQTT")
	pk.Connect.Clean = true
	pk.Connect.Keepalive = 60
	pk.Connect.ClientIdentifier = clientID
	pk.Connect.PasswordFlag = true
	pk.Connect.Password = []byte(password)
	m.send(pk)
	return m.expect(packets.Connack)
}

func newMQTTTestServer(t *testing.T) (*server, *httptest.Server) {
	t.Helper()
	cfg := config{key: "are_ep_conformance_localtest", endpointID: "ep_conformance", path: "/v1/edge/connect", mqtt: true}
	srv := &server{cfg: cfg, attempts: make(chan attempt, 64), conns: make(chan *conn, 4)}
	b, err := newMQTTBroker(srv)
	if err != nil {
		t.Fatal(err)
	}
	srv.mqtt = b
	ts := httptest.NewServer(srv)
	t.Cleanup(func() {
		ts.Close()
		b.close()
	})
	return srv, ts
}

func TestMQTTModeRefusalsAndPlan(t *testing.T) {
	srv, ts := newMQTTTestServer(t)
	if ack := dialTestMQTT(t, ts).connect("ep_conformance", "are_ep_conformance_wrong"); ack.ReasonCode != 5 {
		t.Fatalf("wrong key: connack %d, want 5", ack.ReasonCode)
	}
	if a := <-srv.attempts; a.status != 401 || a.auth != "Bearer are_ep_conformance_wrong" {
		t.Fatalf("attempt %+v", a)
	}
	if ack := dialTestMQTT(t, ts).connect("ep_other", "are_ep_conformance_localtest"); ack.ReasonCode != 5 {
		t.Fatalf("wrong client id: connack %d, want 5", ack.ReasonCode)
	}
	<-srv.attempts
	srv.setPlan(503)
	if ack := dialTestMQTT(t, ts).connect("ep_conformance", "are_ep_conformance_localtest"); ack.ReasonCode != 3 {
		t.Fatalf("planned 503: connack %d, want 3 (server unavailable)", ack.ReasonCode)
	}
	if a := <-srv.attempts; a.status != 503 {
		t.Fatalf("attempt %+v", a)
	}
}

func TestMQTTModeFramesBothWays(t *testing.T) {
	srv, ts := newMQTTTestServer(t)
	m := dialTestMQTT(t, ts)
	if ack := m.connect("ep_conformance", "are_ep_conformance_localtest"); ack.ReasonCode != 0 {
		t.Fatalf("connack %d", ack.ReasonCode)
	}
	if a := <-srv.attempts; a.status != 101 || a.auth != "Bearer are_ep_conformance_localtest" {
		t.Fatalf("attempt %+v", a)
	}
	var c *conn
	select {
	case c = <-srv.conns:
	case <-time.After(5 * time.Second):
		t.Fatal("no connection")
	}
	m.send(packets.Packet{FixedHeader: packets.FixedHeader{Type: packets.Subscribe, Qos: 1}, PacketID: 1,
		Filters: packets.Subscriptions{{Filter: downTopic("ep_conformance"), Qos: 1}}})
	if sa := m.expect(packets.Suback); len(sa.ReasonCodes) != 1 || sa.ReasonCodes[0] != 1 {
		t.Fatalf("suback %v", sa.ReasonCodes)
	}
	m.send(packets.Packet{FixedHeader: packets.FixedHeader{Type: packets.Publish, Qos: 1}, PacketID: 2,
		TopicName: upTopic("ep_conformance"), Payload: []byte(`{"v":1,"type":"hello","fw":"t","capabilities":{}}`)})
	m.expect(packets.Puback)
	select {
	case f := <-c.frames:
		if f.typ != "hello" || f.perr != nil {
			t.Fatalf("frame %+v", f)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("hello not delivered")
	}
	if err := c.send(map[string]any{"v": 1, "type": "welcome", "endpoint_id": "ep_conformance"}); err != nil {
		t.Fatal(err)
	}
	pk := m.expect(packets.Publish)
	var w map[string]any
	_ = json.Unmarshal(pk.Payload, &w)
	if pk.TopicName != downTopic("ep_conformance") || pk.FixedHeader.Qos != 1 || w["type"] != "welcome" {
		t.Fatalf("down publish %s %d %v", pk.TopicName, pk.FixedHeader.Qos, w)
	}
	// A publish on another topic drops the client, as the router does.
	m.send(packets.Packet{FixedHeader: packets.FixedHeader{Type: packets.Publish, Qos: 1}, PacketID: 3, TopicName: "edge/v1/ep_x/up", Payload: []byte(`{}`)})
	for {
		if _, err := m.read(); err != nil {
			break
		}
	}
	select {
	case _, open := <-c.frames:
		if open {
			t.Fatal("frame after the client was dropped")
		}
	case <-time.After(5 * time.Second):
		t.Fatal("frames not closed after the drop")
	}
}

func TestSleepCheck(t *testing.T) {
	s := newSession(config{})
	c := &conn{frames: make(chan inFrame)}
	f := inFrame{at: time.Now(), typ: "sleep", m: map[string]json.RawMessage{"for_s": json.RawMessage(`120`)}}
	s.onSleep(c, f)
	if !s.sleepSeen || s.sleepProblem != "" || s.sleepFor != 120 {
		t.Fatalf("valid sleep: %+v", s.sleepProblem)
	}
	s2 := newSession(config{})
	s2.onSleep(c, inFrame{at: time.Now(), typ: "sleep", m: map[string]json.RawMessage{"for_s": json.RawMessage(`0`)}})
	if s2.sleepProblem == "" {
		t.Fatal("for_s 0 accepted")
	}
}

package main

import (
	"encoding/json"
	"net"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	"github.com/gorilla/websocket"
)

const demoDoc = `{"resources":[{"key":"relay1","resource_type":"device","name":"Living room switch",
"commands":{"set_relay":{"class":"undoable","input_schema":{"type":"object","properties":{"on":{"type":"boolean"}},"required":["on"],"additionalProperties":false}}},
"events":{"button_pressed":{"payload_schema":{"type":"object"}}},
"state_schema":{"type":"object","properties":{"relay":{"type":"boolean"}}}}]}`

func TestParseDocumentAcceptsDemo(t *testing.T) {
	doc, problems := parseDocument([]byte(demoDoc))
	if problems != nil {
		t.Fatalf("problems: %v", problems)
	}
	r := doc.resource("relay1")
	if r == nil || r.compiledInputs["set_relay"] == nil || r.compiledState == nil {
		t.Fatalf("schemas not compiled: %+v", r)
	}
	if err := validate(r.compiledState, json.RawMessage(`{"relay":true}`)); err != nil {
		t.Fatal(err)
	}
	if err := validate(r.compiledState, json.RawMessage(`{"relay":"on"}`)); err == nil {
		t.Fatal("state with a string relay passed")
	}
}

func TestParseDocumentRefuses(t *testing.T) {
	cases := map[string]string{
		"unknown field":  `{"resources":[{"key":"r","resource_type":"device","colour":"red"}]}`,
		"bad key":        `{"resources":[{"key":"Relay","resource_type":"device"}]}`,
		"bad class":      `{"resources":[{"key":"r","commands":{"x":{"class":"maybe","input_schema":{}}}}]}`,
		"remote ref":     `{"resources":[{"key":"r","state_schema":{"$ref":"https://example.com/s.json"}}]}`,
		"schema array":   `{"resources":[{"key":"r","state_schema":[1]}]}`,
		"bad schema":     `{"resources":[{"key":"r","state_schema":{"type":"nope"}}]}`,
		"duplicate key":  `{"resources":[{"key":"r"},{"key":"r"}]}`,
		"draft 7 schema": `{"resources":[{"key":"r","state_schema":{"$schema":"http://json-schema.org/draft-07/schema#"}}]}`,
	}
	for name, raw := range cases {
		if _, problems := parseDocument([]byte(raw)); problems == nil {
			t.Errorf("%s: accepted", name)
		}
	}
}

func TestSynthesizeArgs(t *testing.T) {
	doc, _ := parseDocument([]byte(demoDoc))
	r := doc.resource("relay1")
	args := synthesizeArgs(r.Commands["set_relay"].InputSchema)
	if string(args) != `{"on":true}` {
		t.Fatalf("args %s", args)
	}
	if err := validate(r.compiledInputs["set_relay"], args); err != nil {
		t.Fatal(err)
	}
}

func TestBackoffAndJitterJudgement(t *testing.T) {
	ok := &check{}
	checkBackoff(ok, []time.Duration{1300 * time.Millisecond, 2600 * time.Millisecond, 5100 * time.Millisecond})
	if ok.failed {
		t.Fatalf("good gaps failed: %v", ok.notes)
	}
	fast := &check{}
	checkBackoff(fast, []time.Duration{50 * time.Millisecond, 60 * time.Millisecond})
	if !fast.failed {
		t.Fatal("fast retries passed")
	}
	flat := &check{}
	checkBackoff(flat, []time.Duration{time.Second, time.Second, time.Second})
	if !flat.failed {
		t.Fatal("constant 1 s retries passed")
	}
	if !noJitter([]time.Duration{time.Second, 2 * time.Second, 4 * time.Second}) {
		t.Fatal("exact powers of two not flagged")
	}
	if noJitter([]time.Duration{1300 * time.Millisecond, 2 * time.Second}) {
		t.Fatal("jittered gaps flagged")
	}
}

func TestMaxPerSecond(t *testing.T) {
	base := time.Now()
	var ts []time.Time
	for i := 0; i < 50; i++ {
		ts = append(ts, base)
	}
	for i := 1; i <= 10; i++ {
		ts = append(ts, base.Add(time.Duration(i)*100*time.Millisecond))
	}
	if got := maxPerSecond(ts); got != 59 {
		t.Fatalf("got %d", got)
	}
}

// A client that retries without backoff and announces an invalid document must fail checks 1 and 2.
func TestBadClientFails(t *testing.T) {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	cfg := config{addr: ln.Addr().String(), key: "are_ep_t_k", endpointID: "ep_t", path: "/v1/edge/connect",
		pingInterval: time.Second, soak: time.Second, firstWait: 5 * time.Second, eventWait: time.Second,
		revokeWait: time.Second, burstMin: 50}
	s := newSession(cfg)
	done := make(chan int)
	go func() { done <- s.execute(ln) }()

	url := "ws://" + ln.Addr().String() + "/v1/edge/connect"
	h := http.Header{"Authorization": {"Bearer are_ep_t_k"}}
	var c *websocket.Conn
	for i := 0; i < 3 && c == nil; i++ { // no backoff at all
		c, _, _ = websocket.DefaultDialer.Dial(url, h)
	}
	if c == nil {
		t.Fatal("never connected")
	}
	_ = c.WriteJSON(map[string]any{"v": 2, "type": "hello", "fw": "bad-1",
		"capabilities": json.RawMessage(`{"resources":[{"key":"relay1","commands":{"x":{"class":"maybe"}}}]}`)})
	_, msg, _ := c.ReadMessage()
	if !strings.Contains(string(msg), "invalid_capabilities") {
		t.Errorf("want an invalid_capabilities error frame, got %s", msg)
	}
	select {
	case code := <-done:
		if code == 0 {
			t.Fatal("bad client passed")
		}
	case <-time.After(20 * time.Second):
		t.Fatal("run did not finish")
	}
	if !s.checks[1].failed {
		t.Errorf("check 1 passed for a client without backoff: %v", s.checks[1].notes)
	}
	if !s.checks[2].failed {
		t.Errorf("check 2 passed for an invalid document")
	}
}

func TestProvisionRoute(t *testing.T) {
	cfg := config{key: "are_ep_conformance_localtest", endpointID: "ep_conformance", path: "/v1/edge/connect",
		provisioningKey: "arp_pk_conformance_localtest"}
	s := newSession(cfg)
	srv := httptest.NewServer(s.srv)
	defer srv.Close()
	post := func(auth, body string) (int, map[string]any) {
		req, _ := http.NewRequest(http.MethodPost, srv.URL+provisionPath, strings.NewReader(body))
		if auth != "" {
			req.Header.Set("Authorization", auth)
		}
		resp, err := http.DefaultClient.Do(req)
		if err != nil {
			t.Fatal(err)
		}
		defer resp.Body.Close()
		var out map[string]any
		_ = json.NewDecoder(resp.Body).Decode(&out)
		return resp.StatusCode, out
	}
	if code, out := post("Bearer nope", `{"hardware_id":"AA"}`); code != 401 || out["error"] != "invalid_provisioning_key" {
		t.Fatalf("bad key: %d %v", code, out)
	}
	if code, out := post("Bearer arp_pk_conformance_localtest", `{"hardware_id":"a b"}`); code != 400 || out["error"] != "invalid_hardware_id" {
		t.Fatalf("bad hardware id: %d %v", code, out)
	}
	code, out := post("Bearer arp_pk_conformance_localtest", `{"hardware_id":"AA:BB","fw":"1","lib":"x"}`)
	if code != 201 || out["key"] != cfg.key || out["endpoint_id"] != cfg.endpointID || out["status"] != "active" {
		t.Fatalf("provision: %d %v", code, out)
	}
	s.srv.mu.Lock()
	s.srv.connected = true
	s.srv.mu.Unlock()
	if code, out := post("Bearer arp_pk_conformance_localtest", `{"hardware_id":"AA:BB"}`); code != 409 || out["error"] != "already_provisioned" {
		t.Fatalf("after connect: %d %v", code, out)
	}
	if got := s.provisionReport(); got != 0 {
		t.Fatalf("one good provision reported as a failure")
	}
}

func TestParseRecordID(t *testing.T) {
	good := map[string][3]int64{"1.2.3": {1, 2, 3}, "0.1.1": {0, 1, 1}, "4294967295.7.12": {4294967295, 7, 12}}
	for id, want := range good {
		g, b, h, ok := parseRecordID(id)
		if !ok || [3]int64{g, b, h} != want {
			t.Errorf("parseRecordID(%q) = %d %d %d %v", id, g, b, h, ok)
		}
	}
	for _, id := range []string{"", "1.2", "1.2.0", "1.2.3.4", "a.b.c", "01.2.3", "1..3", "-1.2.3", "1.2.3 "} {
		if _, _, _, ok := parseRecordID(id); ok {
			t.Errorf("parseRecordID(%q) accepted", id)
		}
	}
}

func TestCapabilityDeliveryAndDurability(t *testing.T) {
	ok := `{"resources":[{"key":"d","commands":{"a":{"class":"final","delivery":"confirmed","max_trigger_age_s":120},
		"b":{"class":"undoable","delivery":"desired_state","max_queue_s":3600,"tracking":"journal"},
		"c":{"class":"read_only","retry":"never"}},
		"events":{"e":{"durability":"persistent","fallback":"ram","overflow":"drop_newest"},"f":{"max_age_s":600}},
		"state_history":"ram"}]}`
	if _, problems := parseDocument([]byte(ok)); problems != nil {
		t.Fatalf("valid document refused: %v", problems)
	}
	bad := []string{
		`{"resources":[{"key":"d","commands":{"a":{"class":"final","delivery":"scheduled"}}}]}`,
		`{"resources":[{"key":"d","commands":{"a":{"class":"final","tracking":"volatile"}}}]}`,
		`{"resources":[{"key":"d","commands":{"a":{"class":"read_only","max_queue_s":60}}}]}`,
		`{"resources":[{"key":"d","commands":{"a":{"class":"undoable","retry":"idempotent"}}}]}`,
		`{"resources":[{"key":"d","commands":{"a":{"class":"final","max_trigger_age_s":0}}}]}`,
		`{"resources":[{"key":"d","events":{"e":{"fallback":"ram"}}}]}`,
		`{"resources":[{"key":"d","events":{"e":{"durability":"disk"}}}]}`,
		`{"resources":[{"key":"d","events":{"e":{"max_age_s":604801}}}]}`,
		`{"resources":[{"key":"d","state_history":"always"}]}`,
	}
	for _, doc := range bad {
		if _, problems := parseDocument([]byte(doc)); problems == nil {
			t.Errorf("accepted %s", doc)
		}
	}
}

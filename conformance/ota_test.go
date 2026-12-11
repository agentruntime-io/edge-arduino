package main

import (
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"testing"
	"time"

	"github.com/gorilla/websocket"
)

func TestOTACanonicalAndKeyMatchVectors(t *testing.T) {
	raw, err := os.ReadFile("../test/vectors/ota_vectors.json")
	if err != nil {
		t.Fatal(err)
	}
	var v struct {
		Canonical []struct {
			Canonical string `json:"canonical"`
			Manifest  struct {
				V               int    `json:"v"`
				Product         string `json:"product"`
				Target          string `json:"target"`
				Version         string `json:"version"`
				SecurityVersion int64  `json:"security_version"`
				Size            int64  `json:"size"`
				SHA256          string `json:"sha256"`
				KeyID           string `json:"key_id"`
				CreatedAt       string `json:"created_at"`
			} `json:"manifest"`
		} `json:"canonical"`
		Keys map[string]struct {
			KeyID string `json:"key_id"`
		} `json:"keys"`
	}
	if err := json.Unmarshal(raw, &v); err != nil {
		t.Fatal(err)
	}
	for _, c := range v.Canonical {
		m := c.Manifest
		got := otaManifest{m.V, m.Product, m.Target, m.Version, m.SecurityVersion, m.Size, m.SHA256, m.KeyID, m.CreatedAt}.canonical()
		if got != c.Canonical {
			t.Errorf("canonical\n got %s\nwant %s", got, c.Canonical)
		}
	}
	s, err := newOTASigner()
	if err != nil {
		t.Fatal(err)
	}
	if s.keyID != v.Keys["a"].KeyID {
		t.Fatalf("signer key id %s, vectors say %s", s.keyID, v.Keys["a"].KeyID)
	}
}

func TestJudgeSequence(t *testing.T) {
	good := []string{"accepted", "downloading:0", "downloading:50", "downloading:100", "verifying", "installing", "rebooting"}
	if msg := judgeSequence(good); msg != "" {
		t.Fatalf("good sequence refused: %s", msg)
	}
	bad := map[string][]string{
		"no accepted":   {"downloading:100", "verifying", "installing", "rebooting"},
		"pct not tens":  {"accepted", "downloading:15", "downloading:100", "verifying", "installing", "rebooting"},
		"pct falls":     {"accepted", "downloading:50", "downloading:40", "downloading:100", "verifying", "installing", "rebooting"},
		"never 100":     {"accepted", "downloading:90", "verifying", "installing", "rebooting"},
		"no verifying":  {"accepted", "downloading:100", "installing", "rebooting"},
		"failed at end": {"accepted", "downloading:100", "verifying", "failed:hash_mismatch"},
	}
	for name, seq := range bad {
		if judgeSequence(seq) == "" {
			t.Errorf("%s: accepted", name)
		}
	}
}

// scriptedOTAClient plays a device through the -ota checks. acceptBad makes it accept the badly signed offer.
func scriptedOTAClient(t *testing.T, addr, key string, acceptBad bool) {
	h := http.Header{"Authorization": {"Bearer " + key}}
	url := "ws://" + addr + "/v1/edge/connect"
	doc := json.RawMessage(demoDoc)
	dial := func(hello map[string]any) *websocket.Conn {
		var c *websocket.Conn
		var err error
		for i := 0; i < 50; i++ {
			if c, _, err = websocket.DefaultDialer.Dial(url, h); err == nil {
				break
			}
			time.Sleep(100 * time.Millisecond)
		}
		if err != nil {
			t.Errorf("dial: %v", err)
			return nil
		}
		_ = c.WriteJSON(hello)
		_, _, _ = c.ReadMessage() // welcome
		return c
	}
	status := func(c *websocket.Conn, id, st string, extra ...any) {
		m := map[string]any{"v": 2, "type": "ota_status", "id": id, "status": st}
		for i := 0; i+1 < len(extra); i += 2 {
			m[extra[i].(string)] = extra[i+1]
		}
		_ = c.WriteJSON(m)
	}
	get := func(path string, from int) []byte {
		req, _ := http.NewRequest(http.MethodGet, "http://"+addr+path, nil)
		req.Header.Set("Authorization", "Bearer "+key)
		if from > 0 {
			req.Header.Set("Range", fmt.Sprintf("bytes=%d-", from))
		}
		resp, err := http.DefaultClient.Do(req)
		if err != nil {
			return nil
		}
		defer resp.Body.Close()
		b, _ := io.ReadAll(resp.Body) // a dropped download ends early with an error
		return b
	}
	device := map[string]any{"lib": "scripted/1", "features": []string{"ota"}, "boot": 1, "generation": 0,
		"ota": map[string]any{"target": "esp32", "product": "pump-ctl", "key_ids": []string{"k_0b9343b0651d6ce5"},
			"security_version": 1, "slot_bytes": 1310720}}
	c := dial(map[string]any{"v": 2, "type": "hello", "fw": "1.0.0", "capabilities": doc, "device": device})
	if c == nil {
		return
	}
	var okID, version string
	for okID == "" {
		_, msg, err := c.ReadMessage()
		if err != nil {
			t.Errorf("read: %v", err)
			return
		}
		var f map[string]any
		_ = json.Unmarshal(msg, &f)
		if f["type"] != "ota" {
			continue
		}
		id := f["id"].(string)
		if id == "rt_conformance_bad" {
			if acceptBad {
				status(c, id, "accepted")
			} else {
				status(c, id, "failed", "error", "bad_signature")
			}
			continue
		}
		okID = id
		var m struct {
			Version string `json:"version"`
		}
		_ = json.Unmarshal([]byte(f["manifest"].(string)), &m)
		version = m.Version
		status(c, id, "accepted")
		status(c, id, "downloading", "pct", 0)
		first := get(f["url"].(string), 0)
		rest := get(f["url"].(string), len(first))
		if len(first)+len(rest) != otaImageSize {
			t.Errorf("downloaded %d+%d bytes", len(first), len(rest))
		}
		for p := 10; p <= 100; p += 10 {
			status(c, id, "downloading", "pct", p)
		}
		status(c, id, "verifying")
		status(c, id, "installing")
		status(c, id, "rebooting")
	}
	time.Sleep(200 * time.Millisecond)
	_ = c.Close()
	c = dial(map[string]any{"v": 2, "type": "hello", "fw": version, "capabilities": doc, "device": device,
		"ota": map[string]any{"id": okID, "result": "booted"}})
	if c == nil {
		return
	}
	status(c, okID, "confirmed")
	time.Sleep(500 * time.Millisecond)
	_ = c.Close()
}

func runOTASession(t *testing.T, acceptBad bool) (*session, int) {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	cfg := config{addr: ln.Addr().String(), key: "are_ep_t_k", endpointID: "ep_t", path: "/v1/edge/connect",
		firstWait: 5 * time.Second, ota: true}
	s := newSession(cfg)
	done := make(chan int)
	go func() { done <- s.executeOTA(ln) }()
	go scriptedOTAClient(t, ln.Addr().String(), cfg.key, acceptBad)
	select {
	case code := <-done:
		return s, code
	case <-time.After(60 * time.Second):
		t.Fatal("run did not finish")
	}
	return nil, 0
}

func TestOTAGoodClientPasses(t *testing.T) {
	if _, code := runOTASession(t, false); code != 0 {
		t.Fatalf("a correct client failed the over-the-air checks (code %d)", code)
	}
}

func TestOTAClientAcceptingABadSignatureFails(t *testing.T) {
	if _, code := runOTASession(t, true); code == 0 {
		t.Fatal("a client that accepted a badly signed image passed")
	}
}

package main

// Over-the-air update checks (-ota; Edge Phase 5 part C, EDGE_PHASE5_SPEC.md section 4). Separate from the checklist:
// with -ota the server runs these five checks instead.
//
//	O1  hello announces "ota" with target, product, key_ids (the test signing key), security_version, slot_bytes
//	O2  an offer with a bad signature is refused with failed/bad_signature and nothing is downloaded
//	O3  a signed offer runs accepted, downloading (pct in steps of 10 up to 100), verifying, installing, rebooting
//	O4  after the first download is dropped halfway, the client resumes with Range: bytes=<n>- (answered 206)
//	O5  after the restart, hello carries ota {id, result: booted} and the manifest's fw; after the welcome the client
//	    sends ota_status confirmed
//
// The image is signed at run time with the published TEST key "a" of test/vectors/ota_vectors.json, so the client
// must trust that key (the host client and the OtaRelay example's default do). The image is served at
// /v1/edge/firmware/{id} with the endpoint key, like the router.

import (
	"crypto/ecdsa"
	"crypto/rand"
	"crypto/sha256"
	"crypto/x509"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"encoding/pem"
	"fmt"
	"net"
	"net/http"
	"os"
	"strconv"
	"strings"
	"sync"
	"time"
)

const firmwarePath = "/v1/edge/firmware/"

// testSigningKeyPEM is the published TEST key "a" (test/vectors/ota_vectors.json). Never trust it in real firmware.
const testSigningKeyPEM = `-----BEGIN PRIVATE KEY-----
MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQg7X9ysxj2G6FwUvqY
WPW3/nKixFtNpRXkBSXLQKXSojShRANCAATonrkSIgHqEwTMFEMhRKMMNhkqrWdo
wwJJ/XDElHtHiOG/KJuscnZilbKfVHTEUf/1jPa2KX3zGDJy48XisqOE
-----END PRIVATE KEY-----
`

const (
	otaVersion   = "2.0.0-conformance"
	otaImageSize = 64 * 1024
)

// otaManifest is the signed manifest; canonical() is the platform's canonical form (control-service
// internal/edge/firmware.go).
type otaManifest struct {
	V               int
	Product         string
	Target          string
	Version         string
	SecurityVersion int64
	Size            int64
	SHA256          string
	KeyID           string
	CreatedAt       string
}

func (m otaManifest) canonical() string {
	return `{"created_at":"` + m.CreatedAt + `","key_id":"` + m.KeyID + `","product":"` + m.Product +
		`","security_version":` + strconv.FormatInt(m.SecurityVersion, 10) + `,"sha256":"` + m.SHA256 +
		`","size":` + strconv.FormatInt(m.Size, 10) + `,"target":"` + m.Target + `","v":` + strconv.Itoa(m.V) +
		`,"version":"` + m.Version + `"}`
}

type otaSigner struct {
	key   *ecdsa.PrivateKey
	keyID string
}

func newOTASigner() (*otaSigner, error) {
	block, _ := pem.Decode([]byte(testSigningKeyPEM))
	if block == nil {
		return nil, fmt.Errorf("test key is not PEM")
	}
	k, err := x509.ParsePKCS8PrivateKey(block.Bytes)
	if err != nil {
		return nil, err
	}
	ec, ok := k.(*ecdsa.PrivateKey)
	if !ok {
		return nil, fmt.Errorf("test key is not ECDSA")
	}
	der, err := x509.MarshalPKIXPublicKey(&ec.PublicKey)
	if err != nil {
		return nil, err
	}
	sum := sha256.Sum256(der)
	return &otaSigner{key: ec, keyID: "k_" + hex.EncodeToString(sum[:])[:16]}, nil
}

func (o *otaSigner) sign(manifest string) (string, error) {
	digest := sha256.Sum256([]byte(manifest))
	sig, err := ecdsa.SignASN1(rand.Reader, o.key, digest[:])
	if err != nil {
		return "", err
	}
	return base64.StdEncoding.EncodeToString(sig), nil
}

// firmwareServer serves offered images like the router's download route: the endpoint key, Range resume (206), and
// X-Firmware-SHA256. With dropFirst the first request without Range is cut off halfway.
type firmwareServer struct {
	mu        sync.Mutex
	key       string
	images    map[string][]byte
	dropFirst bool
	dropped   bool
	requests  []fwRequest
}

type fwRequest struct {
	id, auth, rng string
	status        int
	from          int64
}

func (s *server) serveFirmware(w http.ResponseWriter, r *http.Request) { s.fw.serve(w, r) }

func (f *firmwareServer) serve(w http.ResponseWriter, r *http.Request) {
	id := strings.TrimPrefix(r.URL.Path, firmwarePath)
	req := fwRequest{id: id, auth: r.Header.Get("Authorization"), rng: r.Header.Get("Range")}
	f.mu.Lock()
	img, ok := f.images[id]
	drop := f.dropFirst && !f.dropped && req.rng == ""
	if drop {
		f.dropped = true
	}
	f.mu.Unlock()
	record := func(status int) {
		req.status = status
		f.mu.Lock()
		f.requests = append(f.requests, req)
		f.mu.Unlock()
	}
	switch {
	case r.Method != http.MethodGet:
		record(405)
		http.Error(w, "GET only", http.StatusMethodNotAllowed)
		return
	case req.auth != "Bearer "+f.key:
		record(401)
		http.Error(w, `{"error":"unauthorized"}`, http.StatusUnauthorized)
		return
	case !ok:
		record(403)
		http.Error(w, `{"error":"no_live_offer"}`, http.StatusForbidden)
		return
	}
	sum := sha256.Sum256(img)
	sha := hex.EncodeToString(sum[:])
	if req.rng != "" {
		var from int64 = -1
		if strings.HasPrefix(req.rng, "bytes=") && strings.HasSuffix(req.rng, "-") {
			from, _ = strconv.ParseInt(strings.TrimSuffix(strings.TrimPrefix(req.rng, "bytes="), "-"), 10, 64)
		}
		if from < 0 || from >= int64(len(img)) {
			record(416)
			w.Header().Set("Content-Range", fmt.Sprintf("bytes */%d", len(img)))
			http.Error(w, "range not satisfiable", http.StatusRequestedRangeNotSatisfiable)
			return
		}
		req.from = from
		record(206)
		h := w.Header()
		h.Set("Accept-Ranges", "bytes")
		h.Set("Content-Range", fmt.Sprintf("bytes %d-%d/%d", from, len(img)-1, len(img)))
		h.Set("Content-Length", strconv.Itoa(len(img)-int(from)))
		h.Set("X-Firmware-SHA256", sha)
		h.Set("Content-Type", "application/octet-stream")
		w.WriteHeader(http.StatusPartialContent)
		_, _ = w.Write(img[from:])
		return
	}
	if drop {
		// Announce the whole image, send half, then cut the connection (a dropped download).
		record(200)
		hj, ok := w.(http.Hijacker)
		if !ok {
			http.Error(w, "no hijack", http.StatusInternalServerError)
			return
		}
		c, buf, err := hj.Hijack()
		if err != nil {
			return
		}
		fmt.Fprintf(buf, "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nAccept-Ranges: bytes\r\n"+
			"Content-Length: %d\r\nX-Firmware-SHA256: %s\r\n\r\n", len(img), sha)
		_, _ = buf.Write(img[:len(img)/2])
		_ = buf.Flush()
		time.Sleep(100 * time.Millisecond)
		_ = c.Close()
		return
	}
	record(200)
	h := w.Header()
	h.Set("Accept-Ranges", "bytes")
	h.Set("Content-Length", strconv.Itoa(len(img)))
	h.Set("X-Firmware-SHA256", sha)
	h.Set("Content-Type", "application/octet-stream")
	_, _ = w.Write(img)
}

func (f *firmwareServer) requestsFor(id string) []fwRequest {
	f.mu.Lock()
	defer f.mu.Unlock()
	var out []fwRequest
	for _, r := range f.requests {
		if r.id == id {
			out = append(out, r)
		}
	}
	return out
}

// helloOTA is the hello's device.ota block.
type helloOTA struct {
	Target          string   `json:"target"`
	Product         string   `json:"product"`
	KeyIDs          []string `json:"key_ids"`
	SecurityVersion *int64   `json:"security_version"`
	SlotBytes       int64    `json:"slot_bytes"`
}

// otaStatus waits for the next ota_status frame of `id` (others are skipped).
func otaStatus(l *live, id string, d time.Duration) (map[string]json.RawMessage, bool) {
	deadline := time.After(d)
	for {
		select {
		case f := <-l.ota:
			if str(f.m["id"]) == id {
				return f.m, true
			}
		case <-l.closed:
			return nil, false
		case <-deadline:
			return nil, false
		}
	}
}

func statusText(m map[string]json.RawMessage) string {
	s := str(m["status"])
	if p, ok := m["pct"]; ok {
		s += ":" + string(p)
	}
	if e := str(m["error"]); e != "" {
		s += ":" + e
	}
	return s
}

// executeOTA serves on ln and runs the over-the-air checks; it returns 0 when all of them pass.
func (s *session) executeOTA(ln net.Listener) (code int) {
	cfg, srv := s.cfg, s.srv
	titles := []string{
		"Announces ota in hello (target, product, key_ids with the test key, security_version, slot_bytes)",
		"Refuses an offer with a bad signature (failed: bad_signature) and downloads nothing",
		"Runs a signed update: accepted, downloading every 10% to 100, verifying, installing, rebooting",
		"Resumes a dropped download with Range: bytes=<n>- (206)",
		"After the restart: hello carries ota {id, result: booted} and the new fw; then ota_status confirmed",
	}
	checks := make([]*check, len(titles))
	for i, t := range titles {
		checks[i] = &check{title: t}
	}
	defer func() {
		fmt.Printf("\nEdge over-the-air update results\n")
		failed := 0
		for i, c := range checks {
			res := "PASS"
			if !c.ran {
				res, failed = "NOT RUN", failed+1
			} else if c.failed {
				res, failed = "FAIL", failed+1
			}
			fmt.Printf("O%d. %-7s %s\n", i+1, res, c.title)
			for _, n := range c.notes {
				fmt.Printf("            %s\n", n)
			}
		}
		if failed == 0 {
			fmt.Printf("\nAll %d over-the-air checks passed.\n", len(checks))
		} else {
			fmt.Printf("\n%d of %d over-the-air checks did not pass.\n", failed, len(checks))
			code = 1
		}
	}()

	signer, err := newOTASigner()
	if err != nil {
		fmt.Fprintln(os.Stderr, "test signing key:", err)
		return 2
	}
	srv.fw = &firmwareServer{key: cfg.key, images: map[string][]byte{}, dropFirst: true}
	httpSrv := &http.Server{Handler: srv}
	go func() {
		if err := httpSrv.Serve(ln); err != nil && err != http.ErrServerClosed {
			fmt.Fprintln(os.Stderr, "server:", err)
			os.Exit(2)
		}
	}()
	defer httpSrv.Close()
	fmt.Printf("Edge conformance server: over-the-air updates\n  URL: ws://%s%s\n  key: %s\n  signing key id: %s (test key a)\n\nStart the client now.\n\n",
		ln.Addr(), cfg.path, cfg.key, signer.keyID)

	// O1. hello with the ota block.
	c1 := checks[0]
	if _, ok := s.waitAttempt(cfg.firstWait); !ok {
		c1.fail("no connection attempt within %s", cfg.firstWait)
		return 1
	}
	conn1, ok := s.waitConn(5 * time.Second)
	if !ok {
		c1.fail("WebSocket upgrade did not complete")
		return 1
	}
	l := s.route(conn1)
	if !s.greet(l, true, nil) {
		c1.fail("no valid hello")
		return 1
	}
	s.mu.Lock()
	hello := s.lastHello
	s.mu.Unlock()
	var dev struct {
		Features []string  `json:"features"`
		OTA      *helloOTA `json:"ota"`
	}
	_ = json.Unmarshal(hello["device"], &dev)
	hasFeature := false
	for _, f := range dev.Features {
		hasFeature = hasFeature || f == "ota"
	}
	o := dev.OTA
	switch {
	case !hasFeature:
		c1.fail("hello.device.features does not list ota")
	case o == nil:
		c1.fail("hello.device.ota is missing")
	case !validTarget(o.Target) || !validProduct(o.Product):
		c1.fail("device.ota target %q / product %q are not valid names", o.Target, o.Product)
	case len(o.KeyIDs) == 0 || len(o.KeyIDs) > 2:
		c1.fail("device.ota.key_ids has %d entries (want 1 or 2)", len(o.KeyIDs))
	case !contains(o.KeyIDs, signer.keyID):
		c1.fail("device.ota.key_ids %v does not include the test key %s", o.KeyIDs, signer.keyID)
	case o.SecurityVersion == nil || *o.SecurityVersion < 0:
		c1.fail("device.ota.security_version is missing or negative")
	case o.SlotBytes < otaImageSize:
		c1.fail("device.ota.slot_bytes %d is smaller than the %d-byte test image", o.SlotBytes, otaImageSize)
	default:
		c1.note("ota: product %s, target %s, security_version %d, slot %d bytes, keys %v", o.Product, o.Target,
			*o.SecurityVersion, o.SlotBytes, o.KeyIDs)
	}
	if c1.failed {
		return 1
	}

	image := make([]byte, otaImageSize)
	_, _ = rand.Read(image)
	sum := sha256.Sum256(image)
	m := otaManifest{V: 1, Product: o.Product, Target: o.Target, Version: otaVersion, SecurityVersion: *o.SecurityVersion,
		Size: int64(len(image)), SHA256: hex.EncodeToString(sum[:]), KeyID: signer.keyID,
		CreatedAt: time.Now().UTC().Format("2006-01-02T15:04:05Z")}
	offer := func(id, manifest, sig string) error {
		return l.c.send(map[string]any{"v": protoV, "type": "ota", "id": id, "url": firmwarePath + id, "manifest": manifest,
			"sig": sig, "ttl_ms": 600000})
	}

	// O2. A signature over another manifest.
	c2 := checks[1]
	other := m
	other.Version = otaVersion + ".other"
	badSig, _ := signer.sign(other.canonical())
	srv.fw.mu.Lock()
	srv.fw.images["rt_conformance_bad"] = image
	srv.fw.mu.Unlock()
	_ = offer("rt_conformance_bad", m.canonical(), badSig)
	s.logf("offered rt_conformance_bad with a signature over another manifest")
	if st, ok := otaStatus(l, "rt_conformance_bad", 15*time.Second); !ok {
		c2.fail("no ota_status for the badly signed offer within 15 s")
	} else if got := statusText(st); got != "failed:bad_signature" {
		c2.fail("answered %s, want failed with error bad_signature", got)
	} else {
		c2.note("refused: failed, bad_signature")
	}
	time.Sleep(500 * time.Millisecond)
	if n := len(srv.fw.requestsFor("rt_conformance_bad")); n > 0 {
		c2.fail("downloaded the badly signed image (%d request(s))", n)
	}

	// O3, O4. A signed update, the first download dropped halfway.
	c3, c4 := checks[2], checks[3]
	sig, err := signer.sign(m.canonical())
	if err != nil {
		c3.fail("signing: %v", err)
		return 1
	}
	srv.fw.mu.Lock()
	srv.fw.images["rt_conformance_ok"] = image
	srv.fw.mu.Unlock()
	_ = offer("rt_conformance_ok", m.canonical(), sig)
	s.logf("offered rt_conformance_ok (%s, %d bytes); the first download is cut off halfway", otaVersion, len(image))
	var seq []string
	for {
		st, ok := otaStatus(l, "rt_conformance_ok", 60*time.Second)
		if !ok {
			c3.fail("status sequence stopped after %v (no ota_status within 60 s or the socket closed)", seq)
			break
		}
		seq = append(seq, statusText(st))
		if str(st["status"]) == "rebooting" || str(st["status"]) == "failed" {
			break
		}
	}
	if !c3.failed {
		if msg := judgeSequence(seq); msg != "" {
			c3.fail("%s: %v", msg, seq)
		} else {
			c3.note("%s", strings.Join(seq, " "))
		}
	}
	reqs := srv.fw.requestsFor("rt_conformance_ok")
	resumed := false
	for i, r := range reqs {
		if r.auth != "Bearer "+cfg.key {
			c4.fail("request %d: Authorization is not the endpoint key", i+1)
		}
		if i > 0 && r.status == 206 && r.from > 0 {
			resumed = true
			c4.note("resumed at byte %d of %d (Range: %s)", r.from, len(image), r.rng)
		}
	}
	if len(reqs) == 0 {
		c4.fail("the image was never requested")
	} else if !resumed {
		c4.fail("no Range request after the drop (requests: %d)", len(reqs))
	}

	// O5. The restart into the new image.
	c5 := checks[4]
	if c3.failed {
		c5.fail("not run: the update did not reach rebooting")
		return 1
	}
	conn2, ok := s.waitConn(90 * time.Second)
	if !ok {
		c5.fail("the client did not reconnect within 90 s of rebooting")
		return 1
	}
	l2 := s.route(conn2)
	if !s.greet(l2, false, nil) {
		c5.fail("no valid hello after the restart")
		return 1
	}
	s.mu.Lock()
	hello = s.lastHello
	s.mu.Unlock()
	var res struct {
		ID     string `json:"id"`
		Result string `json:"result"`
	}
	_ = json.Unmarshal(hello["ota"], &res)
	if res.ID != "rt_conformance_ok" || res.Result != "booted" {
		c5.fail("hello.ota is %s, want {\"id\":\"rt_conformance_ok\",\"result\":\"booted\"}", string(hello["ota"]))
	}
	if fw := str(hello["fw"]); fw != otaVersion {
		c5.fail("hello.fw is %q, want the manifest's version %q", fw, otaVersion)
	}
	if st, ok := otaStatus(l2, "rt_conformance_ok", 10*time.Second); !ok {
		c5.fail("no ota_status confirmed within 10 s of the welcome")
	} else if got := statusText(st); got != "confirmed" {
		c5.fail("ota_status %s after the welcome, want confirmed", got)
	} else if !c5.failed {
		c5.note("booted %s, confirmed", otaVersion)
	}
	return 0
}

// judgeSequence checks accepted, downloading (pct multiples of 10, rising, ending at 100), verifying, installing,
// rebooting. It returns "" when the sequence is right.
func judgeSequence(seq []string) string {
	if len(seq) == 0 || seq[0] != "accepted" {
		return "does not start with accepted"
	}
	i, last := 1, -1
	for ; i < len(seq) && strings.HasPrefix(seq[i], "downloading:"); i++ {
		p, err := strconv.Atoi(strings.TrimPrefix(seq[i], "downloading:"))
		if err != nil || p%10 != 0 || p < 0 || p > 100 || p <= last {
			return "downloading pct must rise in steps of 10"
		}
		last = p
	}
	if last != 100 {
		return "downloading never reached 100"
	}
	rest := seq[i:]
	want := []string{"verifying", "installing", "rebooting"}
	if len(rest) != len(want) {
		return "after downloading want verifying, installing, rebooting"
	}
	for j := range want {
		if rest[j] != want[j] {
			return "after downloading want verifying, installing, rebooting"
		}
	}
	return ""
}

func contains(list []string, v string) bool {
	for _, x := range list {
		if x == v {
			return true
		}
	}
	return false
}

func validProduct(s string) bool { return otaName(s, 64, "._-") }
func validTarget(s string) bool  { return otaName(s, 32, "_-") }

func otaName(s string, max int, extra string) bool {
	if s == "" || len(s) > max {
		return false
	}
	for i, c := range s {
		ok := (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (i > 0 && strings.ContainsRune(extra, c))
		if !ok {
			return false
		}
	}
	return true
}

package main

// Passes and the client runner. With -codec both (the default) every check group runs twice, once per codec (compact
// protocol spec 12): the base checklist, -reliability RC1-RC10 and -compact C1-C11. Each pass is a fresh session on
// the same listener, so a pass starts from a clean server state, and the client is started again for it.
//
// With -client the server starts the client itself: the command line given, plus --codec <json|compact> (not with an
// explicit -codec json, so a client without the flag works as before) and the pass's own flags (--reliability --store
// DIR for the reliability device; --profile, --profile-hash, --compact-checks and --max-rx in the -compact phases;
// PORTING.md section 4). A client that exits with a code other than 0 is started again, like a board booting (the
// reliability client exits on purpose at fault points). Without -client the server prints the flags and waits for
// the operator to start the client.

import (
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"time"
)

func run(cfg config) int {
	if cfg.compact && cfg.mqtt {
		fmt.Fprintln(os.Stderr, "-compact runs over the WebSocket only (MQTT has no ping frames: check C9 does not apply)")
		return 2
	}
	ln, err := net.Listen("tcp", cfg.addr)
	if err != nil {
		fmt.Fprintln(os.Stderr, "listen:", err)
		return 2
	}
	codecs := []string{cfg.codec}
	switch {
	case cfg.ota && cfg.codec == "both":
		codecs = []string{""} // one pass in the codec the client picks
	case cfg.codec == "both":
		codecs = []string{codecJSON, codecCompact}
	}
	var runner *clientRunner
	if cfg.client != "" {
		if runner, err = newClientRunner(cfg); err != nil {
			fmt.Fprintln(os.Stderr, "-client:", err)
			return 2
		}
		defer runner.close()
		fmt.Printf("The server starts the client for every pass: %s (output: %s)\n", cfg.client, runner.logPath)
	}
	d := &dispatcher{}
	stop := startHTTP(cfg, ln, d)
	defer stop()
	pl := &passListener{Listener: ln, d: d}
	type result struct {
		codec string
		code  int
	}
	var results []result
	for i, codec := range codecs {
		pcfg := cfg
		pcfg.codec = codec
		if runner != nil {
			pcfg.launcher = runner
		}
		if len(codecs) > 1 {
			fmt.Printf("\n===== Pass %d of %d: %s codec =====\n\n", i+1, len(codecs), codec)
		}
		s := newSession(pcfg)
		var code int
		switch {
		case cfg.ota:
			code = s.executeOTA(pl)
		case cfg.reliability:
			code = s.executeReliability(pl)
		case cfg.compact:
			code = s.executeCompact(pl)
		default:
			code = s.execute(pl)
		}
		s.stopClient()
		results = append(results, result{codec, code})
	}
	worst := 0
	if len(results) > 1 {
		fmt.Printf("\n===== Passes =====\n")
	}
	for _, r := range results {
		if len(results) > 1 {
			verdict := "all checks passed"
			if r.code != 0 {
				verdict = "some checks did not pass"
			}
			fmt.Printf("  %-8s %s\n", r.codec, verdict)
		}
		worst = max(worst, r.code)
	}
	return worst
}

// dispatcher hands requests to the current pass's server (503 between passes).
type dispatcher struct {
	mu sync.Mutex
	h  http.Handler
}

func (d *dispatcher) set(h http.Handler) {
	d.mu.Lock()
	d.h = h
	d.mu.Unlock()
}

func (d *dispatcher) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	d.mu.Lock()
	h := d.h
	d.mu.Unlock()
	if h == nil {
		http.Error(w, "between passes", http.StatusServiceUnavailable)
		return
	}
	h.ServeHTTP(w, r)
}

// passListener is the listener of a multi-pass run: a pass registers its server with the dispatcher instead of
// serving the listener itself.
type passListener struct {
	net.Listener
	d *dispatcher
}

// startHTTP serves h on ln (TLS with -tls-cert) until stop is called.
func startHTTP(cfg config, ln net.Listener, h http.Handler) (stop func()) {
	httpSrv := &http.Server{Handler: h}
	go func() {
		var err error
		if cfg.tlsCert != "" {
			err = httpSrv.ServeTLS(ln, cfg.tlsCert, cfg.tlsKey)
		} else {
			err = httpSrv.Serve(ln)
		}
		if err != nil && err != http.ErrServerClosed {
			fmt.Fprintln(os.Stderr, "server:", err)
			os.Exit(2)
		}
	}()
	return func() { _ = httpSrv.Close() }
}

// serve makes this session's server answer on ln: through the dispatcher of a multi-pass run, else (tests, a single
// group) with its own HTTP server.
func (s *session) serve(ln net.Listener) (stop func()) {
	if pl, ok := ln.(*passListener); ok {
		pl.d.set(s.srv)
		return func() { pl.d.set(nil) }
	}
	return startHTTP(s.cfg, ln, s.srv)
}

func (s *session) codecTitle() string {
	if s.cfg.codec == codecJSON || s.cfg.codec == codecCompact {
		return " (" + s.cfg.codec + " codec)"
	}
	return ""
}

func (s *session) heartbeatTitle() string {
	if s.cfg.heartbeat > 0 {
		return fmt.Sprintf("%d s", s.cfg.heartbeat)
	}
	return fmt.Sprintf("the hello's heartbeat_s within %d-%d s, default %d s", s.cfg.hbMin, s.cfg.hbMax, s.cfg.hbDefault)
}

// clientArgs is --codec (when the server passes it) and extra.
func (s *session) clientArgs(extra ...string) []string {
	var args []string
	if s.cfg.codecFlag && (s.cfg.codec == codecJSON || s.cfg.codec == codecCompact) {
		args = append(args, "--codec", s.cfg.codec)
	}
	return append(args, extra...)
}

// startClient starts the client of this pass (or phase) with --codec and extra, or asks the operator to.
func (s *session) startClient(extra ...string) {
	args := s.clientArgs(extra...)
	if s.cfg.launcher != nil {
		s.cfg.launcher.start(args)
		s.logf("started the client: %s", s.cfg.launcher.describe(args))
		return
	}
	if len(args) > 0 {
		fmt.Printf("Start the client now with these flags: %s\n\n", strings.Join(args, " "))
	}
}

// stopClient stops the client the server started (nothing without -client).
func (s *session) stopClient() {
	if s.cfg.launcher != nil {
		s.cfg.launcher.stop()
	}
}

// storeDir is a fresh directory for the reliability device's store (a new board).
func (s *session) storeDir() string {
	dir, err := os.MkdirTemp("", "edge-conformance-store-")
	if err != nil {
		return filepath.Join(os.TempDir(), fmt.Sprintf("edge-conformance-store-%d", time.Now().UnixNano()))
	}
	if s.cfg.launcher != nil {
		s.cfg.launcher.track(dir)
	}
	return filepath.Join(dir, "rel-store")
}

// clientLauncher starts and stops the client of a pass (clientRunner; the tests' simulated device).
type clientLauncher interface {
	start(args []string)
	stop()
	track(dir string)
	describe(args []string) string
}

// clientRunner starts the client process of a pass and starts it again when it exits with a code other than 0.
type clientRunner struct {
	argv    []string
	logPath string
	log     io.Writer
	file    *os.File

	mu   sync.Mutex
	cur  *runningClient
	dirs []string
}

type runningClient struct {
	stop chan struct{}
	done chan struct{}
	mu   sync.Mutex
	cmd  *exec.Cmd
}

func newClientRunner(cfg config) (*clientRunner, error) {
	argv := strings.Fields(cfg.client)
	if len(argv) == 0 {
		return nil, fmt.Errorf("empty command line")
	}
	path := cfg.clientLog
	if path == "" {
		path = filepath.Join(os.TempDir(), "edge-conformance-client.log")
	}
	f, err := os.OpenFile(path, os.O_CREATE|os.O_WRONLY|os.O_APPEND, 0o644)
	if err != nil {
		return nil, err
	}
	return &clientRunner{argv: argv, logPath: path, log: f, file: f}, nil
}

func (r *clientRunner) describe(args []string) string {
	return strings.Join(append(append([]string(nil), r.argv...), args...), " ")
}

func (r *clientRunner) start(args []string) {
	r.stop()
	rc := &runningClient{stop: make(chan struct{}), done: make(chan struct{})}
	r.mu.Lock()
	r.cur = rc
	r.mu.Unlock()
	go func() {
		defer close(rc.done)
		for {
			cmd := exec.Command(r.argv[0], append(append([]string(nil), r.argv[1:]...), args...)...)
			cmd.Stdout, cmd.Stderr = r.log, r.log
			fmt.Fprintf(r.log, "[runner] %s start: %s\n", time.Now().Format(time.TimeOnly), strings.Join(cmd.Args, " "))
			if err := cmd.Start(); err != nil {
				fmt.Fprintf(os.Stderr, "could not start the client: %v\n", err)
				return
			}
			rc.mu.Lock()
			rc.cmd = cmd
			stopped := false
			select {
			case <-rc.stop:
				stopped = true
			default:
			}
			rc.mu.Unlock()
			if stopped {
				_ = cmd.Process.Kill()
			}
			err := cmd.Wait()
			code := 0
			if cmd.ProcessState != nil {
				code = cmd.ProcessState.ExitCode()
			} else if err != nil {
				code = -1
			}
			fmt.Fprintf(r.log, "[runner] %s client exited %d\n", time.Now().Format(time.TimeOnly), code)
			select {
			case <-rc.stop:
				return
			default:
			}
			if code == 0 {
				return
			}
			select {
			case <-rc.stop:
				return
			case <-time.After(200 * time.Millisecond):
			}
		}
	}()
}

func (r *clientRunner) stop() {
	if r == nil {
		return
	}
	r.mu.Lock()
	rc := r.cur
	r.cur = nil
	r.mu.Unlock()
	if rc == nil {
		return
	}
	rc.mu.Lock()
	close(rc.stop)
	if rc.cmd != nil && rc.cmd.Process != nil {
		_ = rc.cmd.Process.Kill()
	}
	rc.mu.Unlock()
	select {
	case <-rc.done:
	case <-time.After(5 * time.Second):
	}
}

func (r *clientRunner) track(dir string) {
	r.mu.Lock()
	r.dirs = append(r.dirs, dir)
	r.mu.Unlock()
}

func (r *clientRunner) close() {
	r.stop()
	r.mu.Lock()
	dirs := r.dirs
	r.mu.Unlock()
	for _, d := range dirs {
		_ = os.RemoveAll(d)
	}
	_ = r.file.Close()
}

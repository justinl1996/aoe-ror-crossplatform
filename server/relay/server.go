package main

import (
	"context"
	"errors"
	"fmt"
	"log/slog"
	"net/http"
	"sync/atomic"
	"time"

	"github.com/coder/websocket"
	"golang.org/x/time/rate"
)

type config struct {
	log          *slog.Logger
	stats        http.Handler // for POST /stats; nil for none
	origins      []string     // allowed Origin hosts besides the server's own
	maxClients   int
	maxRooms     int
	sendQueue    int // frames waiting per client before it is dropped
	framesPerSec int
	bytesPerSec  int
	helloTimeout time.Duration
	pingInterval time.Duration
	pingTimeout  time.Duration
	writeTimeout time.Duration
	listInterval time.Duration
}

func defaultConfig() config {
	return config{
		log:          slog.Default(),
		maxClients:   1000,
		maxRooms:     400,
		sendQueue:    1024,
		framesPerSec: 200,
		bytesPerSec:  64 << 10,
		helloTimeout: 10 * time.Second,
		pingInterval: 10 * time.Second,
		pingTimeout:  20 * time.Second,
		writeTimeout: 10 * time.Second,
		listInterval: 250 * time.Millisecond,
	}
}

// Why the relay ended a connection, for the log.
var (
	errTooSlow  = errors.New("receives too slowly")
	errShutdown = errors.New("relay shutting down")
)

// pingBuild is the build name that the page sends to time a relay
// (port/web/shell.html). Every page load does so, so these connections are
// logged only with -verbose.
const pingBuild = "ping"

type server struct {
	cfg     config
	hub     *hub
	clients atomic.Int64 // open connections, before HELLO too
}

func newServer(cfg config) *server {
	return &server{cfg: cfg, hub: newHub(cfg.maxRooms, cfg.log)}
}

// run sends room list updates until ctx ends, then drops every client.
func (s *server) run(ctx context.Context) {
	tick := time.NewTicker(s.cfg.listInterval)
	defer tick.Stop()
	for {
		select {
		case <-ctx.Done():
			s.hub.killAll()
			return
		case <-tick.C:
			s.hub.flushRooms()
		}
	}
}

func (s *server) handler() http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("GET /relay", s.serveRelay)
	mux.HandleFunc("GET /healthz", func(w http.ResponseWriter, _ *http.Request) {
		w.Write([]byte("ok\n"))
	})
	if s.cfg.stats != nil {
		mux.Handle("POST /stats", s.cfg.stats)
	}
	return mux
}

func (s *server) serveRelay(w http.ResponseWriter, req *http.Request) {
	defer s.clients.Add(-1)
	if s.clients.Add(1) > int64(s.cfg.maxClients) {
		s.cfg.log.Warn("connection refused: server full", "max", s.cfg.maxClients)
		http.Error(w, "server full", http.StatusServiceUnavailable)
		return
	}
	conn, err := websocket.Accept(w, req, &websocket.AcceptOptions{OriginPatterns: s.cfg.origins})
	if err != nil {
		s.cfg.log.Info("connection refused", "origin", req.Header.Get("Origin"), "reason", err)
		return // Accept has answered the request.
	}
	defer conn.CloseNow()
	conn.SetReadLimit(maxFrame)

	ctx, cancel := context.WithCancelCause(req.Context())
	defer cancel(nil)

	build, err := s.readHello(ctx, conn)
	if err != nil {
		s.cfg.log.Info("connection refused", "reason", err)
		conn.Close(websocket.StatusPolicyViolation, err.Error())
		return
	}

	c := &client{build: build, out: make(chan frame, s.cfg.sendQueue), kill: cancel}
	s.hub.add(c)
	defer s.hub.remove(c)
	level := slog.LevelInfo
	if build == pingBuild {
		level = slog.LevelDebug
	}
	start := time.Now()
	s.cfg.log.Log(ctx, level, "client connected", "client", c.id, "build", build, "connections", s.clients.Load())
	go func() { cancel(s.writeLoop(ctx, conn, c)) }()
	go func() { cancel(s.pingLoop(ctx, conn)) }()

	err = s.readLoop(ctx, conn, c)
	reason := err
	if cause := context.Cause(ctx); cause != nil {
		reason = cause // the read only failed because the connection was ended
	} else if status := websocket.CloseStatus(err); status != -1 {
		reason = fmt.Errorf("closed by client (%v)", status)
	}
	s.cfg.log.Log(ctx, level, "client disconnected", "client", c.id, "after", time.Since(start).Round(time.Second), "reason", reason)
	if errors.Is(err, errMalformed) {
		// Leave the room now: the closing handshake can take seconds.
		s.hub.remove(c)
		conn.Close(websocket.StatusPolicyViolation, err.Error())
	}
}

// readHello returns the client's build identifier.
func (s *server) readHello(ctx context.Context, conn *websocket.Conn) (string, error) {
	ctx, cancel := context.WithTimeout(ctx, s.cfg.helloTimeout)
	defer cancel()
	kind, msg, err := conn.Read(ctx)
	if err != nil {
		return "", errors.New("no HELLO")
	}
	r := &reader{b: msg}
	op, version := r.u8(), r.u16()
	if kind != websocket.MessageBinary || r.bad || op != opHello {
		return "", errMalformed
	}
	// Later versions may lay out the rest differently, so check this first.
	if version != protocolVersion {
		conn.Write(ctx, websocket.MessageBinary, newFrame(opReject).u8(opHello).u8(rejectVersion))
		return "", errors.New("unsupported protocol version")
	}
	build := r.str()
	if !r.done() {
		return "", errMalformed
	}
	return build, nil
}

// readLoop handles frames until the connection ends. A client over its rate
// is read more slowly rather than losing frames, which would break its game.
func (s *server) readLoop(ctx context.Context, conn *websocket.Conn, c *client) error {
	frames := rate.NewLimiter(rate.Limit(s.cfg.framesPerSec), 2*s.cfg.framesPerSec)
	bytes := rate.NewLimiter(rate.Limit(s.cfg.bytesPerSec), max(2*s.cfg.bytesPerSec, maxFrame))
	for {
		kind, msg, err := conn.Read(ctx)
		if err != nil {
			return err
		}
		if kind != websocket.MessageBinary {
			return errMalformed
		}
		if err := frames.Wait(ctx); err != nil {
			return err
		}
		if err := bytes.WaitN(ctx, len(msg)); err != nil {
			return err
		}
		if err := s.hub.handle(c, msg); err != nil {
			return err
		}
	}
}

func (s *server) writeLoop(ctx context.Context, conn *websocket.Conn, c *client) error {
	for {
		select {
		case <-ctx.Done():
			return ctx.Err()
		case f := <-c.out:
			writeCtx, cancel := context.WithTimeout(ctx, s.cfg.writeTimeout)
			err := conn.Write(writeCtx, websocket.MessageBinary, f)
			cancel()
			if err != nil {
				return fmt.Errorf("write failed: %w", err)
			}
		}
	}
}

// pingLoop finds connections that died without closing. Browsers answer
// pings by themselves, in hidden tabs too.
func (s *server) pingLoop(ctx context.Context, conn *websocket.Conn) error {
	tick := time.NewTicker(s.cfg.pingInterval)
	defer tick.Stop()
	for {
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-tick.C:
			pingCtx, cancel := context.WithTimeout(ctx, s.cfg.pingTimeout)
			err := conn.Ping(pingCtx)
			cancel()
			if err != nil {
				return fmt.Errorf("no answer to ping: %w", err)
			}
		}
	}
}

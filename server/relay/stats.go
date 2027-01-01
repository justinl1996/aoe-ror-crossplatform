package main

import (
	"database/sql"
	"encoding/json"
	"errors"
	"io"
	"log/slog"
	"net"
	"net/http"
	"net/url"
	"os"
	"path"
	"path/filepath"
	"strings"
	"time"

	"golang.org/x/time/rate"
	_ "modernc.org/sqlite"
)

const (
	maxReport    = 512 // bytes
	maxUserAgent = 300
)

// gameReport is what the page sends when a game starts and when it ends
// (port/web/shell.html).
type gameReport struct {
	Event   string `json:"event"` // start or end
	Game    string `json:"game"`  // random, the same for a game's start and end
	Mode    string `json:"mode"`  // single or multi
	Seconds int    `json:"seconds"`
	Reason  string `json:"reason,omitempty"` // of an end: finished, closed or crashed
}

func (g gameReport) valid() bool {
	if len(g.Game) != 32 || strings.Trim(g.Game, "0123456789abcdef") != "" || g.Mode != "single" && g.Mode != "multi" {
		return false
	}
	switch g.Event {
	case "start":
		return g.Seconds == 0 && g.Reason == ""
	case "end":
		return g.Seconds >= 0 && g.Seconds <= 30*24*3600 &&
			(g.Reason == "finished" || g.Reason == "closed" || g.Reason == "crashed")
	}
	return false
}

// Times are UTC, in the form that SQLite's date functions read.
const (
	statsTime   = "2006-01-02 15:04:05"
	statsSchema = `CREATE TABLE IF NOT EXISTS games (
	id         TEXT PRIMARY KEY,
	mode       TEXT NOT NULL,    -- single or multi
	started_at TEXT NOT NULL,
	ended_at   TEXT,             -- null until the page reports the end
	seconds    INTEGER,
	reason     TEXT,             -- finished, closed or crashed
	ip         TEXT NOT NULL,
	user_agent TEXT NOT NULL
) STRICT;
CREATE INDEX IF NOT EXISTS games_started_at ON games (started_at);`
)

// openStats opens the statistics database, and creates it if needed.
func openStats(file string) (*sql.DB, error) {
	file, err := filepath.Abs(file)
	if err != nil {
		return nil, err
	}
	// Only the relay's user may read it: it holds IP addresses. SQLite gives
	// its -wal and -shm files the same permissions.
	f, err := os.OpenFile(file, os.O_CREATE|os.O_RDWR, 0o600)
	if err != nil {
		return nil, err
	}
	f.Close()
	// With WAL, reading the database does not hold up the relay.
	source := url.URL{Scheme: "file", Path: file, RawQuery: "_pragma=busy_timeout(5000)&_pragma=journal_mode(WAL)&_pragma=synchronous(NORMAL)"}
	db, err := sql.Open("sqlite", source.String())
	if err != nil {
		return nil, err
	}
	db.SetMaxOpenConns(1) // SQLite has one writer at a time
	if _, err := db.Exec(statsSchema); err != nil {
		db.Close()
		return nil, err
	}
	return db, nil
}

// statsHandler keeps the pages' game reports in a database, one row per game.
// Anyone can send a report, so the numbers are only as honest as the senders.
type statsHandler struct {
	origins    []string
	trustProxy bool // take the address from X-Forwarded-For
	log        *slog.Logger
	limit      *rate.Limiter // for all senders, so that nobody can fill the disk quickly
	db         *sql.DB
}

func newStatsHandler(db *sql.DB, cfg config, trustProxy bool) *statsHandler {
	return &statsHandler{
		origins: cfg.origins, trustProxy: trustProxy, log: cfg.log, limit: rate.NewLimiter(20, 200), db: db,
	}
}

func (s *statsHandler) ServeHTTP(w http.ResponseWriter, req *http.Request) {
	if !originAllowed(req, s.origins) {
		http.Error(w, "origin not allowed", http.StatusForbidden)
		return
	}
	if !s.limit.Allow() {
		http.Error(w, "too many reports", http.StatusTooManyRequests)
		return
	}
	body, err := io.ReadAll(http.MaxBytesReader(w, req.Body, maxReport))
	var report gameReport
	if err == nil {
		err = json.Unmarshal(body, &report)
	}
	if err == nil && !report.valid() {
		err = errors.New("invalid report")
	}
	if err != nil {
		http.Error(w, "bad report", http.StatusBadRequest)
		return
	}
	agent := req.UserAgent()
	if len(agent) > maxUserAgent {
		agent = agent[:maxUserAgent]
	}
	err = s.record(report, s.clientIP(req), agent, time.Now().UTC())
	if err != nil {
		s.log.Error("statistics not written", "reason", err)
		http.Error(w, "not recorded", http.StatusInternalServerError)
		return
	}
	w.WriteHeader(http.StatusNoContent)
}

func (s *statsHandler) record(g gameReport, ip, agent string, now time.Time) error {
	if g.Event == "start" {
		_, err := s.db.Exec(`INSERT INTO games (id, mode, started_at, ip, user_agent) VALUES (?, ?, ?, ?, ?)
			ON CONFLICT (id) DO NOTHING`, g.Game, g.Mode, now.Format(statsTime), ip, agent)
		return err
	}
	// The start may be missing: it got lost, or the two arrived in the other order.
	start := now.Add(-time.Duration(g.Seconds) * time.Second)
	_, err := s.db.Exec(`INSERT INTO games (id, mode, started_at, ended_at, seconds, reason, ip, user_agent)
		VALUES (?, ?, ?, ?, ?, ?, ?, ?)
		ON CONFLICT (id) DO UPDATE SET ended_at = excluded.ended_at, seconds = excluded.seconds, reason = excluded.reason
		WHERE ended_at IS NULL`,
		g.Game, g.Mode, start.Format(statsTime), now.Format(statsTime), g.Seconds, g.Reason, ip, agent)
	return err
}

// clientIP returns the sender's address. Behind a proxy that is the last entry
// of X-Forwarded-For: the proxy added it, and senders can forge the others.
func (s *statsHandler) clientIP(req *http.Request) string {
	if s.trustProxy {
		all := strings.Split(strings.Join(req.Header.Values("X-Forwarded-For"), ","), ",")
		if ip := net.ParseIP(strings.TrimSpace(all[len(all)-1])); ip != nil {
			return ip.String()
		}
	}
	host, _, err := net.SplitHostPort(req.RemoteAddr)
	if err != nil {
		return req.RemoteAddr
	}
	return host
}

// originAllowed applies the rule for WebSocket connections: pages from the
// relay's own host or a host in patterns. Browsers always name the origin here.
func originAllowed(req *http.Request, patterns []string) bool {
	origin, err := url.Parse(req.Header.Get("Origin"))
	if err != nil || origin.Host == "" {
		return false
	}
	if strings.EqualFold(origin.Host, req.Host) {
		return true
	}
	for _, pattern := range patterns {
		target := origin.Host
		if strings.Contains(pattern, "://") {
			target = origin.Scheme + "://" + origin.Host
		}
		if ok, _ := path.Match(strings.ToLower(pattern), strings.ToLower(target)); ok {
			return true
		}
	}
	return false
}

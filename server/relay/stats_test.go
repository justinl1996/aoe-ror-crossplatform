package main

import (
	"database/sql"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

const (
	testGame  = "0123456789abcdef0123456789abcdef"
	testStart = `{"event":"start","game":"` + testGame + `","mode":"multi","seconds":0}`
	testEnd   = `{"event":"end","game":"` + testGame + `","mode":"multi","seconds":61,"reason":"closed"}`
)

func testStats(t *testing.T, proxy bool) (*statsHandler, string) {
	t.Helper()
	file := filepath.Join(t.TempDir(), "games?#%.db") // characters that are special in a URL
	db, err := openStats(file)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { db.Close() })
	cfg := testConfig()
	cfg.origins = []string{"localhost:*"}
	return newStatsHandler(db, cfg, proxy), file
}

func postStats(h http.Handler, origin, body string) int {
	req := httptest.NewRequest("POST", "/stats", strings.NewReader(body))
	req.RemoteAddr = "192.0.2.1:5000"
	req.Header.Set("Origin", origin)
	req.Header.Set("User-Agent", "Browser'1")
	req.Header.Add("X-Forwarded-For", "203.0.113.9, 198.51.100.7")
	w := httptest.NewRecorder()
	h.ServeHTTP(w, req)
	return w.Code
}

func rows(t *testing.T, db *sql.DB, where string) (n int) {
	t.Helper()
	if err := db.QueryRow("SELECT count(*) FROM games WHERE " + where).Scan(&n); err != nil {
		t.Fatal(err)
	}
	return n
}

// A game is one row, whichever of its reports arrive, and in any order.
func TestStatsRecord(t *testing.T) {
	const ended = `mode = 'multi' AND seconds = 61 AND reason = 'closed' AND user_agent = 'Browser''1'
		AND unixepoch(ended_at) - unixepoch(started_at) BETWEEN 0 AND 62`
	for name, c := range map[string]struct {
		bodies []string
		want   string
	}{
		"start only":   {[]string{testStart}, "ended_at IS NULL AND seconds IS NULL AND unixepoch(started_at) > 0"},
		"start, end":   {[]string{testStart, testEnd}, ended},
		"end, start":   {[]string{testEnd, testStart}, ended},
		"end only":     {[]string{testEnd}, ended},
		"repeated end": {[]string{testStart, testEnd, strings.Replace(testEnd, "61", "99", 1)}, ended},
	} {
		t.Run(name, func(t *testing.T) {
			h, _ := testStats(t, false)
			for _, body := range c.bodies {
				if code := postStats(h, "http://localhost:8000", body); code != http.StatusNoContent {
					t.Fatalf("status %d", code)
				}
			}
			if all, good := rows(t, h.db, "true"), rows(t, h.db, c.want); all != 1 || good != 1 {
				t.Errorf("%d rows, %d as expected; want 1, 1", all, good)
			}
		})
	}
}

func TestStatsAddress(t *testing.T) {
	// The first forwarded address could be forged.
	for proxy, ip := range map[bool]string{false: "192.0.2.1", true: "198.51.100.7"} {
		h, _ := testStats(t, proxy)
		postStats(h, "http://localhost:8000", testStart)
		if rows(t, h.db, "ip = '"+ip+"'") != 1 {
			t.Errorf("proxy %v: address is not %s", proxy, ip)
		}
	}
}

// The database outlives the relay, and only its user can read it.
func TestStatsReopen(t *testing.T) {
	h, file := testStats(t, false)
	postStats(h, "http://localhost:8000", testStart)
	for _, name := range []string{file, file + "-wal"} {
		info, err := os.Stat(name)
		if err != nil {
			t.Fatal(err)
		}
		if info.Mode().Perm() != 0o600 {
			t.Errorf("%s has mode %v", name, info.Mode())
		}
	}
	h.db.Close()
	db, err := openStats(file)
	if err != nil {
		t.Fatal(err)
	}
	defer db.Close()
	if rows(t, db, "true") != 1 {
		t.Error("the game is gone")
	}
}

func TestStatsRefused(t *testing.T) {
	h, _ := testStats(t, false)
	const page = "http://localhost:8000"
	for _, c := range []struct {
		origin, body string
		want         int
	}{
		{"https://evil.example.com", testStart, 403},
		{"", testStart, 403},
		{page, "junk", 400},
		{page, strings.Replace(testStart, "multi", "other", 1), 400},
		{page, strings.Replace(testStart, testGame, "x", 1), 400},
		{page, testStart + strings.Repeat(" ", maxReport), 400},
	} {
		if got := postStats(h, c.origin, c.body); got != c.want {
			t.Errorf("%q %.60q: %d, want %d", c.origin, c.body, got, c.want)
		}
	}
	if n := rows(t, h.db, "true"); n != 0 {
		t.Errorf("%d rows recorded", n)
	}
}

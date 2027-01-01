// Command aoe-relay forwards multiplayer packets between game clients that
// cannot reach each other directly, such as browsers. It keeps rooms and
// their players in memory and does not interpret game data. See README.md.
package main

import (
	"context"
	"errors"
	"flag"
	"log"
	"log/slog"
	"net"
	"net/http"
	"os"
	"os/signal"
	"strings"
	"syscall"
	"time"
)

func main() {
	cfg := defaultConfig()
	addr := flag.String("addr", "127.0.0.1:8765", "address to listen on")
	origins := flag.String("origins", "", "comma-separated hosts of other sites whose pages may connect, such as play.example.com or localhost:* (the relay's own host is always allowed)")
	flag.IntVar(&cfg.maxClients, "max-clients", cfg.maxClients, "most connections at once")
	flag.IntVar(&cfg.maxRooms, "max-rooms", cfg.maxRooms, "most rooms at once (the game can list 500)")
	verbose := flag.Bool("verbose", false, "also log the pages' ping checks and refused requests")
	statsFile := flag.String("stats", "", "SQLite database file to keep the pages' game statistics in, with IP addresses; empty for none")
	trustProxy := flag.Bool("trust-proxy", false, "for -stats, take addresses from the X-Forwarded-For header that the reverse proxy sets")
	flag.Parse()
	level := slog.LevelInfo
	if *verbose {
		level = slog.LevelDebug
	}
	cfg.log = slog.New(slog.NewTextHandler(os.Stderr, &slog.HandlerOptions{Level: level}))
	for _, origin := range strings.Split(*origins, ",") {
		if origin = strings.TrimSpace(origin); origin != "" {
			cfg.origins = append(cfg.origins, origin)
		}
	}

	if *statsFile != "" {
		db, err := openStats(*statsFile)
		if err != nil {
			log.Fatalf("statistics database: %v", err)
		}
		defer db.Close()
		cfg.stats = newStatsHandler(db, cfg, *trustProxy)
	}

	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()
	s := newServer(cfg)
	go s.run(ctx)

	web := &http.Server{Handler: s.handler(), ReadHeaderTimeout: 10 * time.Second}
	stopped := make(chan struct{})
	go func() {
		defer close(stopped)
		<-ctx.Done()
		timeout, cancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer cancel()
		web.Shutdown(timeout)
	}()

	listener, err := net.Listen("tcp", *addr)
	if err != nil {
		log.Fatal(err)
	}
	cfg.log.Info("listening", "addr", listener.Addr().String(), "origins", cfg.origins, "max-clients", cfg.maxClients, "max-rooms", cfg.maxRooms)
	if err := web.Serve(listener); !errors.Is(err, http.ErrServerClosed) {
		log.Fatal(err)
	}
	<-stopped
	cfg.log.Info("stopped")
}

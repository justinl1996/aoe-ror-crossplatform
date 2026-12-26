// Command aoe-relay forwards multiplayer packets between game clients that
// cannot reach each other directly, such as browsers. It keeps rooms and
// their players in memory and does not interpret game data. See README.md.
package main

import (
	"context"
	"errors"
	"flag"
	"log"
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
	flag.Parse()
	for _, origin := range strings.Split(*origins, ",") {
		if origin = strings.TrimSpace(origin); origin != "" {
			cfg.origins = append(cfg.origins, origin)
		}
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
	log.Printf("listening on %s", listener.Addr())
	if err := web.Serve(listener); !errors.Is(err, http.ErrServerClosed) {
		log.Fatal(err)
	}
	<-stopped
}

package main

import (
	"bytes"
	"context"
	"errors"
	"log/slog"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	"github.com/coder/websocket"
)

// These tests run the real server and talk to it over real WebSockets.

func testConfig() config {
	cfg := defaultConfig()
	cfg.listInterval = 5 * time.Millisecond
	return cfg
}

func startServer(t *testing.T, cfg config) string {
	t.Helper()
	ctx, cancel := context.WithCancel(context.Background())
	s := newServer(cfg)
	go s.run(ctx)
	web := httptest.NewServer(s.handler())
	t.Cleanup(func() { cancel(); web.Close() })
	return "ws" + strings.TrimPrefix(web.URL, "http") + "/relay"
}

type peer struct {
	t    *testing.T
	conn *websocket.Conn
	id   uint32
}

func dial(t *testing.T, url string) *peer {
	t.Helper()
	conn, _, err := websocket.Dial(context.Background(), url, nil)
	if err != nil {
		t.Fatal(err)
	}
	conn.SetReadLimit(1 << 20)
	t.Cleanup(func() { conn.CloseNow() })
	return &peer{t: t, conn: conn}
}

func hello(build string) frame { return newFrame(opHello).u16(protocolVersion).str(build) }

func connect(t *testing.T, url, build string) *peer {
	t.Helper()
	p := dial(t, url)
	p.send(hello(build))
	r := p.expect(opWelcome)
	if v := r.u16(); v != protocolVersion {
		t.Fatalf("version %d", v)
	}
	if p.id = r.u32(); p.id == 0 || !r.done() {
		t.Fatal("bad WELCOME")
	}
	return p
}

func (p *peer) send(f frame) {
	p.t.Helper()
	if err := p.conn.Write(context.Background(), websocket.MessageBinary, f); err != nil {
		p.t.Fatal(err)
	}
}

func (p *peer) read() ([]byte, error) {
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	_, msg, err := p.conn.Read(ctx)
	return msg, err
}

// next returns the next frame, passing over room lists, which come at any time.
func (p *peer) next() *reader {
	p.t.Helper()
	for {
		msg, err := p.read()
		if err != nil {
			p.t.Fatal(err)
		}
		if msg[0] != opRooms {
			return &reader{b: msg}
		}
	}
}

func (p *peer) expect(op byte) *reader {
	p.t.Helper()
	r := p.next()
	if got := r.u8(); got != op {
		p.t.Fatalf("client %d: got opcode %#x, want %#x", p.id, got, op)
	}
	return r
}

func (p *peer) expectFrame(want frame) {
	p.t.Helper()
	if got := p.next().b; !bytes.Equal(got, want) {
		p.t.Fatalf("client %d: got % x, want % x", p.id, got, []byte(want))
	}
}

func (p *peer) expectClosed(code websocket.StatusCode) {
	p.t.Helper()
	for {
		if _, err := p.read(); err != nil {
			if got := websocket.CloseStatus(err); got != code {
				p.t.Fatalf("close status %v (%v), want %v", got, err, code)
			}
			return
		}
	}
}

type listed struct {
	id       guid
	cur, max byte
	title    string
}

// waitRooms reads room lists until one satisfies ok.
func (p *peer) waitRooms(ok func([]listed) bool) {
	p.t.Helper()
	for {
		msg, err := p.read()
		if err != nil {
			p.t.Fatal("no matching room list: ", err)
		}
		r := &reader{b: msg}
		if op := r.u8(); op != opRooms {
			p.t.Fatalf("got opcode %#x while waiting for a room list", op)
		}
		rooms := make([]listed, r.u16())
		for i := range rooms {
			rooms[i] = listed{r.guid(), r.u8(), r.u8(), r.str()}
		}
		if !r.done() {
			p.t.Fatal("bad ROOMS")
		}
		if ok(rooms) {
			return
		}
	}
}

func createFrame(id guid, limit byte, title, name string) frame {
	return newFrame(opCreate).bytes(id[:]).u8(limit).str(title).names(names{name, "info"})
}

func joinFrame(id guid, name string) frame {
	return newFrame(opJoin).bytes(id[:]).names(names{name, "info"})
}

func joinedFrame(id guid, host uint32, limit byte, title string, members ...any) frame {
	f := newFrame(opJoined).bytes(id[:]).u32(host).u8(limit).str(title).u8(byte(len(members) / 2))
	for i := 0; i < len(members); i += 2 {
		f = f.u32(members[i].(*peer).id).names(names{members[i+1].(string), "info"})
	}
	return f
}

var testRoom = guid{1, 2, 3}

// threePlayers sets up a room with a host and two others, checking the
// roster and the announcements on the way.
func threePlayers(t *testing.T, url string) (a, b, c *peer) {
	t.Helper()
	a, b, c = connect(t, url, "v"), connect(t, url, "v"), connect(t, url, "v")
	a.send(createFrame(testRoom, 8, "Game", "Ann"))
	a.expectFrame(joinedFrame(testRoom, a.id, 8, "Game", a, "Ann"))
	b.send(joinFrame(testRoom, "Bob"))
	b.expectFrame(joinedFrame(testRoom, a.id, 8, "Game", a, "Ann", b, "Bob"))
	a.expectFrame(newFrame(opPlayerJoined).u32(b.id).names(names{"Bob", "info"}))
	c.send(joinFrame(testRoom, "Cat"))
	c.expectFrame(joinedFrame(testRoom, a.id, 8, "Game", a, "Ann", b, "Bob", c, "Cat"))
	for _, p := range []*peer{a, b} {
		p.expectFrame(newFrame(opPlayerJoined).u32(c.id).names(names{"Cat", "info"}))
	}
	return a, b, c
}

func dataFrom(from, to uint32, data string) frame {
	return newFrame(opDataFrom).u32(from).u32(to).bytes([]byte(data))
}

func sendData(p *peer, to uint32, data string) {
	p.t.Helper()
	p.send(newFrame(opData).u32(to).bytes([]byte(data)))
}

func TestDataRouting(t *testing.T) {
	a, b, c := threePlayers(t, startServer(t, testConfig()))

	sendData(a, 0, "all")
	b.expectFrame(dataFrom(a.id, 0, "all"))
	c.expectFrame(dataFrom(a.id, 0, "all"))

	// Only c gets the direct message; b's next frame is the one after it.
	sendData(a, c.id, "direct")
	sendData(a, a.id, "to self")
	sendData(a, 9999, "to nobody")
	sendData(a, 0, "after")
	c.expectFrame(dataFrom(a.id, c.id, "direct"))
	c.expectFrame(dataFrom(a.id, 0, "after"))
	b.expectFrame(dataFrom(a.id, 0, "after"))

	// a, the sender, got none of its own messages.
	sendData(b, 0, "reply")
	a.expectFrame(dataFrom(b.id, 0, "reply"))

	largest := strings.Repeat("x", maxData)
	sendData(c, 0, largest)
	a.expectFrame(dataFrom(c.id, 0, largest))
}

func TestNameAndHostData(t *testing.T) {
	a, b, c := threePlayers(t, startServer(t, testConfig()))

	b.send(newFrame(opSetName).names(names{"Bea", ""}))
	for _, p := range []*peer{a, c} {
		p.expectFrame(newFrame(opPlayerName).u32(b.id).names(names{"Bea", ""}))
	}

	b.send(newFrame(opSetData).bytes([]byte("not the host")))
	sendData(b, c.id, "marker")
	c.expectFrame(dataFrom(b.id, c.id, "marker"))

	a.send(newFrame(opSetData).bytes([]byte("options")))
	for _, p := range []*peer{b, c} {
		p.expectFrame(newFrame(opPlayerData).u32(a.id).bytes([]byte("options")))
	}
}

func TestPlayerLeavesAndRejoins(t *testing.T) {
	a, b, c := threePlayers(t, startServer(t, testConfig()))
	b.send(newFrame(opLeave))
	for _, p := range []*peer{a, c} {
		p.expectFrame(newFrame(opPlayerLeft).u32(b.id))
	}
	sendData(b, 0, "from outside the room")
	b.send(joinFrame(testRoom, "Bob"))
	b.expectFrame(joinedFrame(testRoom, a.id, 8, "Game", a, "Ann", c, "Cat", b, "Bob"))
	a.expect(opPlayerJoined)
}

func TestHostLeavesBeforeStart(t *testing.T) {
	a, b, c := threePlayers(t, startServer(t, testConfig()))
	a.conn.CloseNow()
	b.expectFrame(newFrame(opRoomClosed))
	c.expectFrame(newFrame(opRoomClosed))
	b.send(joinFrame(testRoom, "Bob"))
	b.expectFrame(newFrame(opReject).u8(opJoin).u8(rejectNoRoom))
}

func TestHostLeavesAfterStart(t *testing.T) {
	url := startServer(t, testConfig())
	a, b, c := threePlayers(t, url)

	b.send(newFrame(opSetOpen).u8(0)) // ignored: b is not the host
	sendData(b, a.id, "marker")
	a.expectFrame(dataFrom(b.id, a.id, "marker"))
	late := connect(t, url, "v")
	late.waitRooms(func(rooms []listed) bool { return len(rooms) == 1 })

	a.send(newFrame(opSetOpen).u8(0))
	late.waitRooms(func(rooms []listed) bool { return len(rooms) == 0 })
	late.send(joinFrame(testRoom, "Dan"))
	late.expectFrame(newFrame(opReject).u8(opJoin).u8(rejectClosed))

	a.conn.CloseNow()
	for _, p := range []*peer{b, c} {
		p.expectFrame(newFrame(opPlayerLeft).u32(a.id))
		p.expectFrame(newFrame(opHost).u32(b.id))
	}
	b.send(newFrame(opSetData).bytes([]byte("new host")))
	c.expectFrame(newFrame(opPlayerData).u32(b.id).bytes([]byte("new host")))
}

func TestRoomList(t *testing.T) {
	url := startServer(t, testConfig())
	watcher, other := connect(t, url, "v"), connect(t, url, "another build")
	a, b := connect(t, url, "v"), connect(t, url, "v")

	is := func(cur byte) func([]listed) bool {
		return func(rooms []listed) bool {
			return len(rooms) == 1 && rooms[0] == listed{testRoom, cur, 2, "Game"}
		}
	}
	a.send(createFrame(testRoom, 2, "Game", "Ann"))
	watcher.waitRooms(is(1))
	b.send(joinFrame(testRoom, "Bob"))
	watcher.waitRooms(is(2))

	watcher.send(joinFrame(testRoom, "Wes"))
	watcher.expectFrame(newFrame(opReject).u8(opJoin).u8(rejectFull))
	other.send(joinFrame(testRoom, "Oz"))
	other.expectFrame(newFrame(opReject).u8(opJoin).u8(rejectNoRoom))

	a.send(newFrame(opLeave))
	watcher.waitRooms(func(rooms []listed) bool { return len(rooms) == 0 })
}

func TestCreateRejected(t *testing.T) {
	cfg := testConfig()
	cfg.maxRooms = 1
	url := startServer(t, cfg)
	a, b := connect(t, url, "v"), connect(t, url, "v")
	a.send(createFrame(testRoom, 8, "Game", "Ann"))
	a.expect(opJoined)
	a.send(createFrame(guid{9}, 8, "Second", "Ann"))
	a.expectFrame(newFrame(opReject).u8(opCreate).u8(rejectInRoom))
	b.send(createFrame(testRoom, 8, "Same", "Bob"))
	b.expectFrame(newFrame(opReject).u8(opCreate).u8(rejectDuplicate))
	b.send(createFrame(guid{9}, 8, "Other", "Bob"))
	b.expectFrame(newFrame(opReject).u8(opCreate).u8(rejectRoomLimit))
}

func TestVersionMismatch(t *testing.T) {
	p := dial(t, startServer(t, testConfig()))
	p.send(newFrame(opHello).u16(protocolVersion + 1).bytes([]byte("a later layout")))
	p.expectFrame(newFrame(opReject).u8(opHello).u8(rejectVersion))
	p.expectClosed(websocket.StatusPolicyViolation)
}

func TestMalformedFramesDisconnect(t *testing.T) {
	url := startServer(t, testConfig())
	for name, f := range map[string]frame{
		"empty":            {},
		"unknown opcode":   newFrame(0x7f),
		"second hello":     hello("v"),
		"truncated join":   newFrame(opJoin).u32(1),
		"trailing bytes":   newFrame(opLeave).u8(0),
		"data without any": newFrame(opData).u32(0),
		"nil room id":      createFrame(guid{}, 8, "Game", "Ann"),
		"nine players":     createFrame(testRoom, 9, "Game", "Ann"),
		"zero in name":     createFrame(testRoom, 8, "Game", "A\x00n"),
		"long name":        createFrame(testRoom, 8, "Game", strings.Repeat("n", maxName+1)),
		"large options":    newFrame(opSetData).bytes(make([]byte, maxPlayerData+1)),
	} {
		t.Run(name, func(t *testing.T) {
			p := connect(t, url, "v")
			p.send(f)
			p.expectClosed(websocket.StatusPolicyViolation)
		})
	}
	t.Run("oversized frame", func(t *testing.T) {
		p := connect(t, url, "v")
		p.send(newFrame(opData).u32(0).bytes(make([]byte, maxData+1)))
		p.expectClosed(websocket.StatusMessageTooBig)
	})
	t.Run("no hello", func(t *testing.T) {
		p := dial(t, url)
		p.send(newFrame(opLeave))
		p.expectClosed(websocket.StatusPolicyViolation)
	})
}

// A client over its rate is slowed down; it loses nothing and stays in order.
func TestRateLimitKeepsFrames(t *testing.T) {
	cfg := testConfig()
	cfg.framesPerSec = 100 // and a burst of 200
	a, b, _ := threePlayers(t, startServer(t, cfg))
	start := time.Now()
	go func() {
		for i := range 250 {
			f := newFrame(opData).u32(b.id).u32(uint32(i))
			if a.conn.Write(context.Background(), websocket.MessageBinary, f) != nil {
				return // b's reads then fail the test
			}
		}
	}()
	for i := range 250 {
		b.expectFrame(newFrame(opDataFrom).u32(a.id).u32(b.id).u32(uint32(i)))
	}
	if took := time.Since(start); took < 300*time.Millisecond {
		t.Fatalf("no limit applied: 250 frames in %v", took)
	}
}

// A client whose queue is full is dropped, and the others are told.
func TestSlowClientDropped(t *testing.T) {
	h := newHub(10, slog.Default())
	var killed error
	fast := &client{out: make(chan frame, 100), kill: func(error) { t.Error("fast client killed") }}
	slow := &client{out: make(chan frame, 4), kill: func(why error) { killed = why }}
	h.add(fast)
	h.add(slow)
	h.handle(fast, createFrame(testRoom, 8, "Game", "Ann"))
	h.handle(slow, joinFrame(testRoom, "Bob"))
	for range 5 {
		h.handle(fast, newFrame(opData).u32(0).u8(1))
	}
	if !errors.Is(killed, errTooSlow) {
		t.Fatalf("slow client: killed = %v", killed)
	}
	h.remove(slow)
	var last frame
	for len(fast.out) > 0 {
		last = <-fast.out
	}
	if !bytes.Equal(last, newFrame(opPlayerLeft).u32(slow.id)) {
		t.Fatalf("last frame % x", []byte(last))
	}
}

// A connection that stops answering pings is dropped.
func TestDeadConnectionDropped(t *testing.T) {
	cfg := testConfig()
	cfg.pingInterval, cfg.pingTimeout = 50*time.Millisecond, 200*time.Millisecond
	url := startServer(t, cfg)
	a, b := connect(t, url, "v"), connect(t, url, "v")
	a.send(createFrame(testRoom, 8, "Game", "Ann"))
	a.expect(opJoined)
	b.send(joinFrame(testRoom, "Bob"))
	// b never reads again, so it answers no pings; a reads on.
	a.expect(opPlayerJoined)
	a.expectFrame(newFrame(opPlayerLeft).u32(b.id))
}

func TestOrigin(t *testing.T) {
	cfg := testConfig()
	cfg.origins = []string{"play.example.com", "localhost:*"}
	url := startServer(t, cfg)
	for origin, allowed := range map[string]bool{
		"https://play.example.com": true,
		"http://localhost:8000":    true,
		"https://evil.example.com": false,
	} {
		conn, _, err := websocket.Dial(context.Background(), url,
			&websocket.DialOptions{HTTPHeader: http.Header{"Origin": {origin}}})
		if (err == nil) != allowed {
			t.Errorf("%s: allowed = %v, want %v", origin, err == nil, allowed)
		}
		if err == nil {
			conn.CloseNow()
		}
	}
}

func TestConnectionLimit(t *testing.T) {
	cfg := testConfig()
	cfg.maxClients = 1
	url := startServer(t, cfg)
	connect(t, url, "v")
	if conn, _, err := websocket.Dial(context.Background(), url, nil); err == nil {
		conn.CloseNow()
		t.Fatal("second connection accepted")
	}
}

func TestShutdownDropsClients(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	s := newServer(testConfig())
	go s.run(ctx)
	web := httptest.NewServer(s.handler())
	defer web.Close()
	p := connect(t, "ws"+strings.TrimPrefix(web.URL, "http")+"/relay", "v")
	cancel()
	for {
		if _, err := p.read(); err != nil {
			if ctxErr := context.DeadlineExceeded; strings.Contains(err.Error(), ctxErr.Error()) {
				t.Fatal("connection left open")
			}
			return
		}
	}
}

// The log follows a room from start to end, without the players' own text.
func TestRoomLog(t *testing.T) {
	var out bytes.Buffer
	h := newHub(10, slog.New(slog.NewTextHandler(&out, nil)))
	add := func() *client {
		c := &client{out: make(chan frame, 100), kill: func(error) {}}
		h.add(c)
		return c
	}
	a, b := add(), add()
	h.handle(a, createFrame(testRoom, 8, "SecretTitle", "Ann"))
	h.handle(b, joinFrame(testRoom, "Bob"))
	h.handle(a, newFrame(opSetOpen).u8(0))
	h.remove(a)
	h.remove(b)
	rest := out.String()
	for _, want := range []string{
		"room created", "player joined", "game started", "player left", "host changed", "player left", "room closed",
	} {
		_, after, ok := strings.Cut(rest, want)
		if !ok {
			t.Fatalf("no %q in order in:\n%s", want, out.String())
		}
		rest = after
	}
	for _, private := range []string{"SecretTitle", "Ann", "Bob"} {
		if strings.Contains(out.String(), private) {
			t.Errorf("%q is in the log", private)
		}
	}
}

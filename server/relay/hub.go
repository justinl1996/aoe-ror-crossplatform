package main

import (
	"log/slog"
	"slices"
	"sync"
	"time"
)

// client is one connection. The hub's mutex guards every field but out.
type client struct {
	id    uint32
	build string
	names names
	room  *room
	out   chan frame
	// kill ends the connection, for the reason given. It must not block or call into the hub.
	kill func(error)
	dead bool
}

// send queues a frame, or drops the client if it reads too slowly: a gap in
// the stream would put its game out of step. The hub's mutex must be held.
func (c *client) send(f frame) {
	if c.dead {
		return
	}
	select {
	case c.out <- f:
	default:
		c.dead = true
		c.kill(errTooSlow)
	}
}

type room struct {
	id      guid
	number  uint32 // names the room in the log
	created time.Time
	build   string
	title   string
	max     int
	open    bool
	host    *client
	members []*client // in the order they joined
}

func (r *room) broadcast(f frame, except *client) {
	for _, m := range r.members {
		if m != except {
			m.send(f)
		}
	}
}

// hub holds all state. Frames are queued with its mutex held, so all members
// of a room see that room's events in the same order.
type hub struct {
	log      *slog.Logger
	mu       sync.Mutex
	maxRooms int
	nextID   uint32
	lastRoom uint32 // the newest room's number
	clients  map[*client]struct{}
	rooms    []*room // in the order they were created
	dirty    bool    // the room list changed since the last flushRooms
}

func newHub(maxRooms int, log *slog.Logger) *hub {
	return &hub{log: log, maxRooms: min(maxRooms, maxListedRooms), clients: map[*client]struct{}{}}
}

func (h *hub) findRoom(id guid) *room {
	for _, r := range h.rooms {
		if r.id == id {
			return r
		}
	}
	return nil
}

// roomList lists the rooms that a client of this build can join or that are
// full. Rooms whose game has started are left out.
func (h *hub) roomList(build string) frame {
	count := 0
	body := frame{}
	for _, r := range h.rooms {
		if r.open && r.build == build {
			count++
			body = body.bytes(r.id[:]).u8(byte(len(r.members))).u8(byte(r.max)).str(r.title)
		}
	}
	return newFrame(opRooms).u16(uint16(count)).bytes(body)
}

// flushRooms sends the room list to clients outside a room if it changed.
// It runs on a timer, so that a burst of changes costs one update.
func (h *hub) flushRooms() {
	h.mu.Lock()
	defer h.mu.Unlock()
	if !h.dirty {
		return
	}
	h.dirty = false
	lists := map[string]frame{}
	for c := range h.clients {
		if c.room != nil {
			continue
		}
		list, ok := lists[c.build]
		if !ok {
			list = h.roomList(c.build)
			lists[c.build] = list
		}
		c.send(list)
	}
}

// add registers a client whose HELLO was accepted.
func (h *hub) add(c *client) {
	h.mu.Lock()
	defer h.mu.Unlock()
	h.nextID++
	if h.nextID == 0 { // 0 means "everyone"
		h.nextID++
	}
	c.id = h.nextID
	h.clients[c] = struct{}{}
	c.send(newFrame(opWelcome).u16(protocolVersion).u32(c.id))
	c.send(h.roomList(c.build))
}

// remove forgets a client whose connection ended.
func (h *hub) remove(c *client) {
	h.mu.Lock()
	defer h.mu.Unlock()
	c.dead = true
	h.leave(c)
	delete(h.clients, c)
}

func (h *hub) killAll() {
	h.mu.Lock()
	defer h.mu.Unlock()
	for c := range h.clients {
		c.dead = true
		c.kill(errShutdown)
	}
}

// handle runs one frame from a client. An error means that the client broke
// the protocol and must be disconnected. Frames that only lost a race, such
// as DATA to a player who just left, are ignored.
func (h *hub) handle(c *client, msg []byte) error {
	r := &reader{b: msg}
	op := r.u8()

	h.mu.Lock()
	defer h.mu.Unlock()
	switch op {
	case opCreate:
		id, limit, title, who := r.guid(), int(r.u8()), r.str(), r.names()
		if !r.done() || id == (guid{}) || limit < 1 || limit > maxPlayersPerRoom {
			return errMalformed
		}
		h.create(c, id, limit, title, who)

	case opJoin:
		id, who := r.guid(), r.names()
		if !r.done() {
			return errMalformed
		}
		h.join(c, id, who)

	case opLeave:
		if !r.done() {
			return errMalformed
		}
		if c.room != nil {
			h.leave(c)
			c.send(h.roomList(c.build))
		}

	case opData:
		to, data := r.u32(), r.rest(maxData)
		if !r.done() {
			return errMalformed
		}
		if c.room == nil {
			return nil
		}
		f := newFrame(opDataFrom).u32(c.id).u32(to).bytes(data)
		if to == 0 {
			c.room.broadcast(f, c)
			return nil
		}
		for _, m := range c.room.members {
			if m.id == to && m != c {
				m.send(f)
			}
		}

	case opSetName:
		who := r.names()
		if !r.done() {
			return errMalformed
		}
		if c.room != nil {
			c.names = who
			c.room.broadcast(newFrame(opPlayerName).u32(c.id).names(who), c)
		}

	case opSetData:
		data := r.rest(maxPlayerData)
		if !r.done() {
			return errMalformed
		}
		// Receivers take this as the host's game options, whoever sent it.
		if c.room != nil && c.room.host == c {
			c.room.broadcast(newFrame(opPlayerData).u32(c.id).bytes(data), c)
		}

	case opSetOpen:
		open := r.u8()
		if !r.done() || open > 1 {
			return errMalformed
		}
		if c.room != nil && c.room.host == c && c.room.open != (open == 1) {
			c.room.open = open == 1
			h.dirty = true
			event := "game started"
			if c.room.open {
				event = "room reopened"
			}
			h.log.Info(event, "room", c.room.number, "players", len(c.room.members))
		}

	default:
		return errMalformed
	}
	return nil
}

func (h *hub) reject(c *client, op, reason byte) {
	h.log.Debug("request refused", "client", c.id, "opcode", op, "reason", reason)
	c.send(newFrame(opReject).u8(op).u8(reason))
}

func (h *hub) create(c *client, id guid, limit int, title string, who names) {
	switch {
	case c.room != nil:
		h.reject(c, opCreate, rejectInRoom)
	case h.findRoom(id) != nil:
		h.reject(c, opCreate, rejectDuplicate)
	case len(h.rooms) >= h.maxRooms:
		h.reject(c, opCreate, rejectRoomLimit)
	default:
		h.lastRoom++
		r := &room{id: id, number: h.lastRoom, created: time.Now(), build: c.build, title: title, max: limit, open: true, host: c}
		h.rooms = append(h.rooms, r)
		h.log.Info("room created", "room", r.number, "host", c.id, "max", limit, "rooms", len(h.rooms))
		h.enter(c, r, who)
	}
}

func (h *hub) join(c *client, id guid, who names) {
	r := h.findRoom(id)
	switch {
	case c.room != nil:
		h.reject(c, opJoin, rejectInRoom)
	case r == nil || r.build != c.build:
		h.reject(c, opJoin, rejectNoRoom)
	case !r.open:
		h.reject(c, opJoin, rejectClosed)
	case len(r.members) >= r.max:
		h.reject(c, opJoin, rejectFull)
	default:
		h.enter(c, r, who)
		h.log.Info("player joined", "room", r.number, "client", c.id, "players", len(r.members))
	}
}

// enter adds a client to a room. The roster goes to the newcomer before the
// others hear of it: the host answers the announcement with the game
// options, which the newcomer can only use once it knows the players.
func (h *hub) enter(c *client, r *room, who names) {
	c.names = who
	c.room = r
	r.members = append(r.members, c)
	f := newFrame(opJoined).bytes(r.id[:]).u32(r.host.id).u8(byte(r.max)).str(r.title).u8(byte(len(r.members)))
	for _, m := range r.members {
		f = f.u32(m.id).names(m.names)
	}
	c.send(f)
	r.broadcast(newFrame(opPlayerJoined).u32(c.id).names(who), c)
	h.dirty = true
}

// leave takes a client out of its room, if it is in one. When the host
// leaves, a started game (a closed room) goes on under the member who joined
// first; a game still being set up ends, as the game itself expects.
func (h *hub) leave(c *client) {
	r := c.room
	if r == nil {
		return
	}
	c.room = nil
	r.members = slices.DeleteFunc(r.members, func(m *client) bool { return m == c })
	h.dirty = true
	h.log.Info("player left", "room", r.number, "client", c.id, "players", len(r.members))

	if len(r.members) > 0 && (r.host != c || !r.open) {
		r.broadcast(newFrame(opPlayerLeft).u32(c.id), nil)
		if r.host == c {
			r.host = r.members[0]
			h.log.Info("host changed", "room", r.number, "host", r.host.id)
			r.broadcast(newFrame(opHost).u32(r.host.id), nil)
		}
		return
	}

	h.rooms = slices.DeleteFunc(h.rooms, func(other *room) bool { return other == r })
	h.log.Info("room closed", "room", r.number, "started", !r.open, "after", time.Since(r.created).Round(time.Second), "rooms", len(h.rooms))
	for _, m := range r.members {
		m.room = nil
		m.send(newFrame(opRoomClosed))
	}
	r.members = nil
}

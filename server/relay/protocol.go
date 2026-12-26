package main

import (
	"encoding/binary"
	"errors"
)

// The wire format is documented in README.md. Each WebSocket binary message
// is one frame: an opcode byte, then little-endian fields.

const protocolVersion = 1

const (
	opHello   = 0x01
	opCreate  = 0x02
	opJoin    = 0x03
	opLeave   = 0x04
	opData    = 0x05
	opSetName = 0x06
	opSetData = 0x07
	opSetOpen = 0x08

	opWelcome      = 0x81
	opRooms        = 0x82
	opJoined       = 0x83
	opReject       = 0x84
	opPlayerJoined = 0x85
	opPlayerLeft   = 0x86
	opDataFrom     = 0x87
	opPlayerName   = 0x88
	opPlayerData   = 0x89
	opHost         = 0x8A
	opRoomClosed   = 0x8B
)

const (
	rejectVersion   = 1
	rejectNoRoom    = 2
	rejectFull      = 3
	rejectClosed    = 4
	rejectInRoom    = 5
	rejectDuplicate = 6
	rejectRoomLimit = 7
)

const (
	// The game's smallest name buffer (class NAME) is 128 bytes, terminator
	// included.
	maxName = 127
	// COMMPLAYEROPTIONS has slots for players 1 to 8.
	maxPlayersPerRoom = 8
	// GetDPLAYMessages never removes a message of 4000 bytes or more from
	// the queue, so one would block its receiver for good.
	maxData = 3999
	// Leaves room for the DPMSG_SETPLAYERORGROUPDATA header the receiving
	// client puts in front, under the same 4000-byte limit.
	maxPlayerData = 3900
	// TCommunications_Sessions holds 501 sessions and does not check.
	maxListedRooms = 500
	// The largest valid frame is DATA: opcode, destination, payload.
	maxFrame = 1 + 4 + maxData
)

type guid [16]byte

type names struct {
	short, long string
}

var errMalformed = errors.New("malformed frame")

// reader decodes one frame. After a failure every read returns zero values;
// check done or err once at the end.
type reader struct {
	b   []byte
	bad bool
}

func (r *reader) take(n int) []byte {
	if r.bad || len(r.b) < n {
		r.bad = true
		return make([]byte, n)
	}
	v := r.b[:n]
	r.b = r.b[n:]
	return v
}

func (r *reader) u8() byte    { return r.take(1)[0] }
func (r *reader) u16() uint16 { return binary.LittleEndian.Uint16(r.take(2)) }
func (r *reader) u32() uint32 { return binary.LittleEndian.Uint32(r.take(4)) }
func (r *reader) guid() guid  { return guid(r.take(16)) }

// str reads a length-prefixed string. The clients treat it as a C string,
// so a zero byte inside is malformed.
func (r *reader) str() string {
	n := int(r.u8())
	if n > maxName {
		r.bad = true
		return ""
	}
	v := r.take(n)
	for _, c := range v {
		if c == 0 {
			r.bad = true
		}
	}
	return string(v)
}

func (r *reader) names() names {
	short := r.str()
	return names{short, r.str()}
}

// rest returns the remaining bytes, which must number 1 to limit.
func (r *reader) rest(limit int) []byte {
	if len(r.b) == 0 || len(r.b) > limit {
		r.bad = true
	}
	v := r.b
	r.b = nil
	return v
}

// done reports whether the frame was well formed and fully consumed.
func (r *reader) done() bool { return !r.bad && len(r.b) == 0 }

type frame []byte

func newFrame(op byte) frame         { return frame{op} }
func (f frame) u8(v byte) frame      { return append(f, v) }
func (f frame) u16(v uint16) frame   { return binary.LittleEndian.AppendUint16(f, v) }
func (f frame) u32(v uint32) frame   { return binary.LittleEndian.AppendUint32(f, v) }
func (f frame) bytes(v []byte) frame { return append(f, v...) }
func (f frame) str(v string) frame   { return append(append(f, byte(len(v))), v...) }
func (f frame) names(v names) frame  { return f.str(v.short).str(v.long) }

func boolByte(v bool) byte {
	if v {
		return 1
	}
	return 0
}

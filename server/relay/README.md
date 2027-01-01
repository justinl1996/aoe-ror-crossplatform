# Multiplayer relay

A WebSocket server that forwards multiplayer packets between game clients.
Browsers cannot accept connections, so players meet in a room here instead.
The relay stands in for a DirectPlay session: it keeps rooms and their
players, and passes game packets on without reading them. The game's own
lockstep, resend and checksum code (`src/com_*.cpp`) runs in the clients.

The client side is `port/net/`, a DirectPlay replacement in the browser build.

## Run

```sh
cd server/relay
go run . -addr 127.0.0.1:8765 -origins 'localhost:*'
go test -race ./...
```

`go run . -h` lists the options. The endpoints are `/relay` (WebSocket) and
`/healthz`.

The browser build (wasm32 only) connects to the address in the page's
`config.json`, by default `wss://au.relay.playaoe.com:47624/relay`
([how to change it](../../port/web/README.md#multiplayer)).
`python tools/relay_client_test.py` tests that client side against this server.

- **Origins.** A page may connect only if it comes from the relay's own host
  or from one in `-origins`. Native clients send no `Origin` and may always
  connect.
- **TLS.** A page served over HTTPS can only connect to `wss://`. Put the
  relay behind a reverse proxy that handles TLS and passes WebSocket upgrades
  and the `Host` header on.
- **Trust.** There are no accounts or room passwords. The connection limit
  covers the whole server, not each address; set address limits in the proxy.
- **Restarts.** Rooms are in memory only, so a restart ends all games.

## Logs

The relay logs to standard error, one `key=value` line per event: connections
and why they ended, refused connections, and rooms from creation to close.
Clients and rooms are numbered from 1 at each start. Player names, room titles,
game data and IP addresses are not logged.

With `-verbose` it also logs requests it refused, such as joining a full room,
and the connections each page makes to time the relays.

## Protocol, version 1

Each binary WebSocket message is one frame: a `u8` opcode, then the fields
below. Integers are little-endian. `str` is a `u8` length and that many bytes
(at most 127, no zero byte), in whatever encoding the clients use. `names` is
two `str`: DirectPlay's short and long name. `guid` is 16 bytes. `bytes` runs
to the end of the frame and is never empty.

### Client to server

| Opcode | Frame | Fields | Notes |
|---|---|---|---|
| `01` | HELLO | `u16` version, `str` build | First frame, within 10 s. Clients see and join only rooms of the same build string, so it should identify the program and its game data. |
| `02` | CREATE | `guid`, `u8` max players (1–8), `str` title, `names` | The client picks a random, nonzero room ID. |
| `03` | JOIN | `guid`, `names` | |
| `04` | LEAVE | | Ignored outside a room. |
| `05` | DATA | `u32` to, `bytes` (up to 3999) | To one player, or with 0 to everyone but the sender. |
| `06` | SET_NAME | `names` | |
| `07` | SET_DATA | `bytes` (up to 3900) | Player data. Ignored unless sent by the host. |
| `08` | SET_OPEN | `u8` 0 or 1 | Whether players may join. The host closes the room when the game starts. Ignored unless sent by the host. |

### Server to client

| Opcode | Frame | Fields | Notes |
|---|---|---|---|
| `81` | WELCOME | `u16` version, `u32` player ID | The ID lasts as long as the connection. It is never 0. |
| `82` | ROOMS | `u16` count, then for each: `guid`, `u8` players, `u8` max, `str` title | The full list of open rooms, full ones included. Sent after WELCOME, after LEAVE, and on changes while outside a room. |
| `83` | JOINED | `guid`, `u32` host ID, `u8` max, `str` title, `u8` count, then for each: `u32` ID, `names` | Answers CREATE and JOIN. Lists all players, the receiver last. |
| `84` | REJECT | `u8` opcode refused, `u8` reason | See below. |
| `85` | PLAYER_JOINED | `u32` ID, `names` | |
| `86` | PLAYER_LEFT | `u32` ID | |
| `87` | DATA | `u32` from, `u32` to, `bytes` | The relay fills in `from`. |
| `88` | PLAYER_NAME | `u32` ID, `names` | |
| `89` | PLAYER_DATA | `u32` ID, `bytes` | |
| `8A` | HOST | `u32` ID | The new host. Sent to all members, after PLAYER_LEFT. |
| `8B` | ROOM_CLOSED | | The host left before the game started. The receiver is outside any room. |

Reject reasons: 1 unsupported version (the connection then closes), 2 no such
room, 3 room full, 4 game already started, 5 already in a room, 6 room ID in
use, 7 too many rooms.

### Behavior clients can rely on

- All members of a room see its events in the same order. A sender does not
  get its own frames back.
- When the host leaves a closed room, the member who joined first becomes
  host. When the host leaves an open room, the room ends.
- After LEAVE, frames from the old room may still arrive. Ignore them until
  the next ROOMS or JOINED.
- A malformed or oversized frame ends the connection. A frame that only lost
  a race, such as DATA to a player who just left, is ignored.
- A client that sends more than 200 frames or 64 KiB per second for long is
  read more slowly; its frames are not dropped. One that receives too slowly
  is disconnected, since a gap would put its game out of step.

The payload limits follow from `GetDPLAYMessages` in `src/com_hand.cpp`,
which never removes a message of 4000 bytes or more from its queue.

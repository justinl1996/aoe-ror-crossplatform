// DirectPlay for the browser build, on top of the multiplayer relay.
//
// The game (src/com_hand.cpp, com_sess.cpp, com_serv.cpp) does its own
// lockstep, acknowledgements, resends and checksums, and uses DirectPlay 3
// only for sessions, players and packets. This file provides those calls;
// server/relay/README.md describes the server and its protocol.
//
// DirectPlay's calls wait for the network, which a browser page cannot do.
// They are answered from local state instead:
//   - the relay sends the list of rooms unasked, so EnumSessions has it;
//   - the relay gives the connection its player ID in advance, and the client
//     picks the session's GUID, so Open and CreatePlayer return at once. If the
//     relay then refuses, the game gets DPSYS_SESSIONLOST, which its Join
//     screen reports as "unable to join".
//
// Each relay is a service provider, a line on the game's connection screen. That
// screen connects to all of them, so that the list of games is there when the
// next one opens; choosing one closes the others.
//
// The relay handles frames in order, so calls made after CreatePlayer need not
// wait for its answer either.
//
// wasm32 only: on wasm64 the game's packets have another layout.

#if defined(AOE_WEB) && !defined(__wasm64__)

#include <windows.h>
#include <dplay.h>
#include <dplobby.h>

#include "relay_socket.h"

#undef remove  // msvcrt.h's macro; the C++ library has a function template
#include <deque>
#include <stdio.h>
#include <string.h>
#include <string>
#include <unistd.h>
#include <vector>

#ifndef AOE_BUILD_ID
#error AOE_BUILD_ID: a string naming this build's sources (tools/build_web.py)
#endif

namespace {

enum { PROTOCOL_VERSION = 1 };

enum {
    OP_HELLO = 0x01,
    OP_CREATE = 0x02,
    OP_JOIN = 0x03,
    OP_LEAVE = 0x04,
    OP_DATA = 0x05,
    OP_SET_NAME = 0x06,
    OP_SET_DATA = 0x07,
    OP_SET_OPEN = 0x08,
    OP_WELCOME = 0x81,
    OP_ROOMS = 0x82,
    OP_JOINED = 0x83,
    OP_REJECT = 0x84,
    OP_PLAYER_JOINED = 0x85,
    OP_PLAYER_LEFT = 0x86,
    OP_DATA_FROM = 0x87,
    OP_PLAYER_NAME = 0x88,
    OP_PLAYER_DATA = 0x89,
    OP_HOST = 0x8A,
    OP_ROOM_CLOSED = 0x8B
};

enum {
    MAX_NAME = 127,
    MAX_PLAYERS = 8,
    MAX_ROOMS = 500,       // TCommunications_Sessions has 501 places
    MAX_DATA = 3999,       // GetDPLAYMessages does not take 4000
    MAX_PLAYER_DATA = 3900
};

// ---------------------------------------------------------------------------
// Frames

int chosen = 0;  // the relay in use: an index for relay_socket.h

class Writer {
  public:
    explicit Writer(int op) { u8(op); }
    Writer& u8(int v) {
        bytes_.push_back((char) v);
        return *this;
    }
    Writer& u32(DWORD v) { return u8(v).u8(v >> 8).u8(v >> 16).u8(v >> 24); }
    Writer& raw(const void* data, int size) {
        bytes_.append((const char*) data, size);
        return *this;
    }
    Writer& str(const std::string& s) { return u8((int) s.size()).raw(s.data(), (int) s.size()); }
    int send() const { return this->send_to(chosen); }
    int send_to(int relay) const { return relay_socket_send(relay, bytes_.data(), (int) bytes_.size()); }

  private:
    std::string bytes_;
};

// After a failure every read gives zeros; check ok() at the end.
class Reader {
  public:
    Reader(const unsigned char* data, int size) : p_(data), left_(size), ok_(true) {}
    int u8() {
        unsigned char v = 0;
        raw(&v, 1);
        return v;
    }
    int u16() {
        int low = u8();
        return low | u8() << 8;
    }
    DWORD u32() {
        DWORD low = u16();
        return low | (DWORD) u16() << 16;
    }
    void raw(void* out, int size) {
        if (size > left_) {
            ok_ = false;
            left_ = 0;
            memset(out, 0, size);
            return;
        }
        memcpy(out, p_, size);
        p_ += size;
        left_ -= size;
    }
    // The game copies names into buffers of MAX_NAME + 1 bytes.
    std::string str() {
        char text[256];
        int size = u8();
        raw(text, size);
        if (size > MAX_NAME)
            ok_ = false;
        return ok_ ? std::string(text, size) : std::string();
    }
    std::string rest(int limit) {
        if (left_ > limit)
            ok_ = false;
        std::string v = ok_ ? std::string((const char*) p_, left_) : std::string();
        left_ = 0;
        return v;
    }
    bool ok() const { return ok_ && left_ == 0; }

  private:
    const unsigned char* p_;
    int left_;
    bool ok_;
};

// ---------------------------------------------------------------------------
// State

struct Player {
    DPID id;
    std::string short_name;
    std::string long_name;
};

struct Room {
    GUID id;
    int players;
    int max;
    std::string title;
};

// A message waiting for Receive. System messages hold pointers into
// themselves: their bytes are laid out as offsets, and Receive turns the
// fields listed in pointers into addresses in the caller's buffer.
struct Message {
    DPID from;
    DPID to;
    std::string bytes;
    std::vector<int> pointers;
};

enum SessionState {
    SESSION_NONE,
    SESSION_OPEN,     // Open was called, CreatePlayer not yet
    SESSION_PLAYING,  // create or join sent; the player exists for the game
    SESSION_LOST      // the relay ended it; the game has not called Close yet
};

struct Relay {
    bool ready;  // WELCOME received
    DPID self;   // kept when the connection ends, for the session it was in
    std::vector<Room> rooms;
};

Relay relays[MAX_RELAYS];

// The session, on the chosen relay.
struct State {
    SessionState session;
    bool creating;
    GUID room;
    int max;
    std::string title;
    DPID host;
    std::vector<Player> players;
    std::deque<Message> inbox;
    // CREATE and JOIN frames without an answer yet. While there are any,
    // other room frames are about a room the game has already left.
    int unanswered;
};

State state;

Player* find_player(DPID id) {
    for (size_t i = 0; i < state.players.size(); ++i) {
        if (state.players[i].id == id)
            return &state.players[i];
    }
    return 0;
}

Room* find_room(const GUID& id) {
    for (size_t i = 0; i < relays[chosen].rooms.size(); ++i) {
        if (memcmp(&relays[chosen].rooms[i].id, &id, sizeof(id)) == 0)
            return &relays[chosen].rooms[i];
    }
    return 0;
}

std::string name_field(const char* text) {
    return text == 0 ? std::string() : std::string(text, strnlen(text, MAX_NAME));
}

Player make_player(DPID id, const DPNAME* name) {
    Player p;
    p.id = id;
    if (name != 0) {
        p.short_name = name_field(name->lpszShortNameA);
        p.long_name = name_field(name->lpszLongNameA);
    }
    return p;
}

// ---------------------------------------------------------------------------
// System messages

// Builds a structure followed by the data that its pointers refer to.
template <class T> class Packed {
  public:
    explicit Packed(const T& head) : bytes_((const char*) &head, sizeof(head)) {}
    // field: the pointer's offset in T.
    void point(size_t field, const void* data, size_t size) {
        while (bytes_.size() % sizeof(void*) != 0)
            bytes_.push_back(0);
        size_t offset = bytes_.size();
        memcpy(&bytes_[field], &offset, sizeof(offset));
        bytes_.append((const char*) data, size);
        pointers_.push_back((int) field);
    }
    void point(size_t field, const std::string& text) { point(field, text.c_str(), text.size() + 1); }

    // As DirectPlay's Get calls: the size alone if the buffer is too small.
    HRESULT copy(void* out, DWORD* size) const {
        DWORD room = out != 0 ? *size : 0;
        *size = (DWORD) bytes_.size();
        if (room < bytes_.size())
            return DPERR_BUFFERTOOSMALL;
        copy_bytes(out, bytes_, pointers_);
        return DP_OK;
    }
    void post() const {
        Message m;
        m.from = DPID_SYSMSG;
        m.to = relays[chosen].self;
        m.bytes = bytes_;
        m.pointers = pointers_;
        state.inbox.push_back(m);
    }
    static void copy_bytes(void* out, const std::string& bytes, const std::vector<int>& pointers) {
        memcpy(out, bytes.data(), bytes.size());
        for (size_t i = 0; i < pointers.size(); ++i) {
            char* field = (char*) out + pointers[i];
            size_t offset;
            memcpy(&offset, field, sizeof(offset));
            char* address = (char*) out + offset;
            memcpy(field, &address, sizeof(address));
        }
    }

  private:
    std::string bytes_;
    std::vector<int> pointers_;
};

void post_simple(DWORD type) {
    DPMSG_GENERIC m;
    m.dwType = type;
    Packed<DPMSG_GENERIC>(m).post();
}

// The offsets of the two name pointers in a structure's DPNAME member.
const size_t SHORT_NAME = offsetof(DPNAME, lpszShortNameA);
const size_t LONG_NAME = offsetof(DPNAME, lpszLongNameA);

template <class T> void post_with_name(T& m, const Player& p) {
    m.dwPlayerType = DPPLAYERTYPE_PLAYER;
    m.dpId = p.id;
    m.dpnName.dwSize = sizeof(DPNAME);
    Packed<T> packed(m);
    packed.point(offsetof(T, dpnName) + SHORT_NAME, p.short_name);
    packed.point(offsetof(T, dpnName) + LONG_NAME, p.long_name);
    packed.post();
}

void post_created(const Player& p) {
    DPMSG_CREATEPLAYERORGROUP m;
    memset(&m, 0, sizeof(m));
    m.dwType = DPSYS_CREATEPLAYERORGROUP;
    m.dwCurrentPlayers = (DWORD) state.players.size();
    post_with_name(m, p);
}

void post_destroyed(const Player& p) {
    DPMSG_DESTROYPLAYERORGROUP m;
    memset(&m, 0, sizeof(m));
    m.dwType = DPSYS_DESTROYPLAYERORGROUP;
    post_with_name(m, p);
}

void post_renamed(const Player& p) {
    DPMSG_SETPLAYERORGROUPNAME m;
    memset(&m, 0, sizeof(m));
    m.dwType = DPSYS_SETPLAYERORGROUPNAME;
    post_with_name(m, p);
}

void post_player_data(DPID id, const std::string& data) {
    DPMSG_SETPLAYERORGROUPDATA m;
    memset(&m, 0, sizeof(m));
    m.dwType = DPSYS_SETPLAYERORGROUPDATA;
    m.dwPlayerType = DPPLAYERTYPE_PLAYER;
    m.dpId = id;
    m.dwDataSize = (DWORD) data.size();
    Packed<DPMSG_SETPLAYERORGROUPDATA> packed(m);
    packed.point(offsetof(DPMSG_SETPLAYERORGROUPDATA, lpData), data.data(), data.size());
    packed.post();
}

// The relay refused or ended the session, or the connection is gone. Only the
// local player is left in it until the game calls Close.
void lose_session(void) {
    if (state.session == SESSION_PLAYING) {
        Player* self = find_player(relays[chosen].self);
        std::vector<Player> left;
        if (self != 0)
            left.push_back(*self);
        state.players = left;
        post_simple(DPSYS_SESSIONLOST);
    }
    if (state.session != SESSION_NONE)
        state.session = SESSION_LOST;
}

// ---------------------------------------------------------------------------
// Frames from the relay

// Players with different game data would drift apart, so the room list is
// limited to those with the same build and the same unit data.
std::string build_string(void) {
    unsigned long long hash = 14695981039346656037ULL;  // FNV-1a
    FILE* file = fopen("data2/empires.dat", "rb");
    if (file != 0) {
        unsigned char chunk[4096];
        size_t size;
        while ((size = fread(chunk, 1, sizeof(chunk), file)) > 0) {
            for (size_t i = 0; i < size; ++i)
                hash = (hash ^ chunk[i]) * 1099511628211ULL;
        }
        fclose(file);
    }
    char text[MAX_NAME + 1];
    snprintf(text, sizeof(text), "web32-%s-%016llx", AOE_BUILD_ID, hash);
    return text;
}

void read_rooms(int relay, Reader& r) {
    std::vector<Room> rooms;
    int count = r.u16();
    for (int i = 0; i < count; ++i) {
        Room room;
        r.raw(&room.id, sizeof(room.id));
        room.players = r.u8();
        room.max = r.u8();
        room.title = r.str();
        if (i < MAX_ROOMS)
            rooms.push_back(room);
    }
    if (r.ok())
        relays[relay].rooms.swap(rooms);
}

void read_joined(Reader& r) {
    std::vector<Player> players;
    GUID room;
    r.raw(&room, sizeof(room));
    DPID host = r.u32();
    int max = r.u8();
    std::string title = r.str();
    int count = r.u8();
    for (int i = 0; i < count; ++i) {
        Player p;
        p.id = r.u32();
        p.short_name = r.str();
        p.long_name = r.str();
        players.push_back(p);
    }
    if (!r.ok())
        return;
    state.host = host;
    state.max = max;
    state.title = title;
    state.players.swap(players);
}

// Frames about the room the game is in.
void read_room_frame(int op, Reader& r) {
    switch (op) {
        case OP_PLAYER_JOINED: {
            Player p;
            p.id = r.u32();
            p.short_name = r.str();
            p.long_name = r.str();
            if (r.ok() && find_player(p.id) == 0) {
                state.players.push_back(p);
                post_created(p);
            }
            break;
        }
        case OP_PLAYER_LEFT: {
            Player* found = find_player(r.u32());
            if (r.ok() && found != 0) {
                Player p = *found;
                state.players.erase(state.players.begin() + (found - &state.players[0]));
                post_destroyed(p);
            }
            break;
        }
        case OP_DATA_FROM: {
            Message m;
            m.from = r.u32();
            m.to = r.u32();
            m.bytes = r.rest(MAX_DATA);
            // An ID of 0 would pass for a system message.
            if (r.ok() && !m.bytes.empty() && find_player(m.from) != 0)
                state.inbox.push_back(m);
            break;
        }
        case OP_PLAYER_NAME: {
            Player* p = find_player(r.u32());
            std::string short_name = r.str();
            std::string long_name = r.str();
            if (r.ok() && p != 0) {
                p->short_name = short_name;
                p->long_name = long_name;
                post_renamed(*p);
            }
            break;
        }
        case OP_PLAYER_DATA: {
            DPID id = r.u32();
            std::string data = r.rest(MAX_PLAYER_DATA);
            if (r.ok() && find_player(id) != 0)
                post_player_data(id, data);
            break;
        }
        case OP_HOST: {
            DPID host = r.u32();
            if (r.ok()) {
                state.host = host;
                if (host == relays[chosen].self)
                    post_simple(DPSYS_HOST);
            }
            break;
        }
        case OP_ROOM_CLOSED:
            lose_session();
            break;
    }
}

void connect_relay(int relay) {
    if (!relays[relay].ready)
        relay_socket_connect(relay);
}

// The player picked this relay on the connection screen.
void choose_relay(int relay) {
    if (state.session != SESSION_NONE)
        return;
    for (int i = 0; i < MAX_RELAYS; ++i) {
        if (i != relay) {
            relay_socket_close(i);
            relays[i].ready = false;
            relays[i].rooms.clear();
        }
    }
    if (relay != chosen) {
        chosen = relay;
        state.unanswered = 0;
    }
    connect_relay(relay);
}

void leave_room(void) {
    if (state.session == SESSION_PLAYING)
        Writer(OP_LEAVE).send();
    state.players.clear();
    state.inbox.clear();
}

}  // namespace

void relay_on_open(int relay) {
    Writer hello(OP_HELLO);
    hello.u8(PROTOCOL_VERSION).u8(0).str(build_string()).send_to(relay);
}

void relay_on_frame(int relay, const unsigned char* data, int size) {
    Reader r(data, size);
    int op = r.u8();
    switch (op) {
        case OP_WELCOME: {
            r.u16();
            DPID self = r.u32();
            if (r.ok()) {
                relays[relay].self = self;
                relays[relay].ready = true;
            }
            break;
        }
        case OP_ROOMS:
            read_rooms(relay, r);
            break;
        case OP_JOINED:
        case OP_REJECT:
            // A version refusal comes before any request; the connection then
            // closes, and multiplayer stays unavailable.
            if (relay != chosen || state.unanswered == 0) {
                fprintf(stderr, "Multiplayer relay: this page is out of date for the relay\n");
                break;
            }
            // Only the answer to the last request is about the current session.
            if (--state.unanswered > 0 || state.session != SESSION_PLAYING)
                break;
            if (op == OP_JOINED) {
                read_joined(r);
            } else {
                int refused = r.u8();
                fprintf(stderr, "Multiplayer relay: request %d refused, reason %d\n", refused, r.u8());
                lose_session();
            }
            break;
        default:
            if (relay == chosen && state.unanswered == 0 && state.session == SESSION_PLAYING)
                read_room_frame(op, r);
            break;
    }
}

void relay_on_close(int relay) {
    relays[relay].ready = false;
    relays[relay].rooms.clear();
    if (relay != chosen)
        return;
    state.unanswered = 0;
    lose_session();
}

// ---------------------------------------------------------------------------
// DirectPlay's interfaces

namespace {

HRESULT set_open(BOOL open) {
    if (state.session != SESSION_PLAYING)
        return DPERR_NOSESSIONS;
    Writer(OP_SET_OPEN).u8(open != 0).send();
    return DP_OK;
}

// Both interfaces are single static objects: the game holds one session.
#define UNSUPPORTED(name, args)      \
    HRESULT STDMETHODCALLTYPE name args { \
        return DPERR_UNSUPPORTED;    \
    }

class RelayPlay3 : public IDirectPlay3 {
  public:
    ULONG refs;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out);
    ULONG STDMETHODCALLTYPE AddRef() { return ++this->refs; }
    ULONG STDMETHODCALLTYPE Release() {
        if (this->refs > 0 && --this->refs == 0)
            this->Close();
        return this->refs;
    }

    HRESULT STDMETHODCALLTYPE EnumSessions(
        LPDPSESSIONDESC2, DWORD, LPDPENUMSESSIONSCALLBACK2 callback, LPVOID context, DWORD
    ) {
        connect_relay(chosen);  // for the next time the player looks
        // The callback may not change the list, but the relay's next one will.
        std::vector<Room> rooms = relays[chosen].rooms;
        for (size_t i = 0; i < rooms.size(); ++i) {
            // DPENUMSESSIONS_AVAILABLE: sessions with room for another player.
            if (rooms[i].players >= rooms[i].max)
                continue;
            DPSESSIONDESC2 desc;
            memset(&desc, 0, sizeof(desc));
            desc.dwSize = sizeof(desc);
            desc.guidInstance = rooms[i].id;
            desc.dwMaxPlayers = rooms[i].max;
            desc.dwCurrentPlayers = rooms[i].players;
            desc.lpszSessionNameA = (LPSTR) rooms[i].title.c_str();
            DWORD timeout = 0;
            if (!callback(&desc, &timeout, 0, context))
                return DP_OK;
        }
        DWORD timeout = 0;
        callback(0, &timeout, DPESC_TIMEDOUT, context);
        return DP_OK;
    }

    HRESULT STDMETHODCALLTYPE Open(LPDPSESSIONDESC2 desc, DWORD flags) {
        if (state.session != SESSION_NONE)
            return DPERR_ALREADYINITIALIZED;
        if (!relays[chosen].ready) {
            connect_relay(chosen);
            return DPERR_NOCONNECTION;
        }
        state.creating = (flags & DPOPEN_CREATE) != 0;
        if (state.creating) {
            if (getentropy(&state.room, sizeof(state.room)) != 0)
                return DPERR_NOCONNECTION;
            state.max = desc->dwMaxPlayers >= 1 && desc->dwMaxPlayers <= MAX_PLAYERS ? desc->dwMaxPlayers : MAX_PLAYERS;
            state.title = name_field(desc->lpszSessionNameA);
        } else {
            // Not listed: it started or ended since the player last looked.
            Room* room = find_room(desc->guidInstance);
            if (room == 0 || room->players >= room->max)
                return DPERR_NONEWPLAYERS;
            state.room = room->id;
            state.max = room->max;
            state.title = room->title;
        }
        state.host = state.creating ? relays[chosen].self : 0;
        state.session = SESSION_OPEN;
        return DP_OK;
    }

    HRESULT STDMETHODCALLTYPE Close() {
        leave_room();
        state.session = SESSION_NONE;
        return DP_OK;
    }

    HRESULT STDMETHODCALLTYPE CreatePlayer(LPDPID id, LPDPNAME name, HANDLE, LPVOID, DWORD, DWORD) {
        if (state.session != SESSION_OPEN)
            return DPERR_CANTCREATEPLAYER;
        Player p = make_player(relays[chosen].self, name);
        Writer request(state.creating ? OP_CREATE : OP_JOIN);
        request.raw(&state.room, sizeof(state.room));
        if (state.creating)
            request.u8(state.max).str(state.title);
        if (!request.str(p.short_name).str(p.long_name).send())
            return DPERR_NOCONNECTION;
        ++state.unanswered;
        state.players.push_back(p);
        state.session = SESSION_PLAYING;
        *id = p.id;
        return DP_OK;
    }

    HRESULT STDMETHODCALLTYPE DestroyPlayer(DPID id) {
        if (id != relays[chosen].self || find_player(id) == 0)
            return DPERR_INVALIDPLAYER;
        leave_room();
        if (state.session == SESSION_PLAYING)
            state.session = SESSION_OPEN;
        return DP_OK;
    }

    HRESULT STDMETHODCALLTYPE EnumPlayers(LPGUID, LPDPENUMPLAYERSCALLBACK2 callback, LPVOID context, DWORD) {
        std::vector<Player> players = state.players;
        for (size_t i = 0; i < players.size(); ++i) {
            DPNAME name;
            memset(&name, 0, sizeof(name));
            name.dwSize = sizeof(name);
            name.lpszShortNameA = (LPSTR) players[i].short_name.c_str();
            name.lpszLongNameA = (LPSTR) players[i].long_name.c_str();
            if (!callback(players[i].id, DPPLAYERTYPE_PLAYER, &name, 0, context))
                break;
        }
        return DP_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPlayerName(DPID id, LPVOID data, LPDWORD size) {
        Player* p = find_player(id);
        if (p == 0)
            return DPERR_INVALIDPLAYER;
        DPNAME name;
        memset(&name, 0, sizeof(name));
        name.dwSize = sizeof(name);
        Packed<DPNAME> packed(name);
        packed.point(SHORT_NAME, p->short_name);
        packed.point(LONG_NAME, p->long_name);
        return packed.copy(data, size);
    }

    HRESULT STDMETHODCALLTYPE GetSessionDesc(LPVOID data, LPDWORD size) {
        if (state.session == SESSION_NONE)
            return DPERR_NOSESSIONS;
        DPSESSIONDESC2 desc;
        memset(&desc, 0, sizeof(desc));
        desc.dwSize = sizeof(desc);
        desc.guidInstance = state.room;
        desc.dwMaxPlayers = state.max;
        desc.dwCurrentPlayers = (DWORD) state.players.size();
        Packed<DPSESSIONDESC2> packed(desc);
        packed.point(offsetof(DPSESSIONDESC2, lpszSessionNameA), state.title);
        return packed.copy(data, size);
    }

    // The game logs these and uses none of them.
    HRESULT STDMETHODCALLTYPE GetCaps(LPDPCAPS caps, DWORD) {
        memset(caps, 0, sizeof(*caps));
        caps->dwSize = sizeof(*caps);
        caps->dwFlags = DPCAPS_GUARANTEEDSUPPORTED | DPCAPS_GUARANTEEDOPTIMIZED;
        if (state.session == SESSION_PLAYING && state.host == relays[chosen].self)
            caps->dwFlags |= DPCAPS_ISHOST;
        caps->dwMaxBufferSize = MAX_DATA;
        caps->dwMaxPlayers = MAX_PLAYERS;
        caps->dwMaxLocalPlayers = 1;
        return DP_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPlayerCaps(DPID, LPDPCAPS caps, DWORD flags) { return this->GetCaps(caps, flags); }

    HRESULT STDMETHODCALLTYPE GetMessageCount(DPID, LPDWORD count) {
        *count = (DWORD) state.inbox.size();
        return DP_OK;
    }

    // The game first asks for the size (DPRECEIVE_PEEK without a buffer),
    // then takes the message.
    HRESULT STDMETHODCALLTYPE Receive(LPDPID from, LPDPID to, DWORD flags, LPVOID data, LPDWORD size) {
        if (state.inbox.empty())
            return DPERR_NOMESSAGES;
        const Message& m = state.inbox.front();
        DWORD room = data != 0 ? *size : 0;
        *from = m.from;
        *to = m.to;
        *size = (DWORD) m.bytes.size();
        if (room < m.bytes.size())
            return DPERR_BUFFERTOOSMALL;
        Packed<DPMSG_GENERIC>::copy_bytes(data, m.bytes, m.pointers);
        if ((flags & DPRECEIVE_PEEK) == 0)
            state.inbox.pop_front();
        return DP_OK;
    }

    HRESULT STDMETHODCALLTYPE Send(DPID from, DPID to, DWORD, LPVOID data, DWORD size) {
        if (size > MAX_DATA)
            return DPERR_SENDTOOBIG;
        if (size == 0)
            return DPERR_INVALIDPARAM;
        // After SESSIONLOST only the local player is left, and nobody listens.
        if (from != relays[chosen].self || (to != DPID_ALLPLAYERS && find_player(to) == 0))
            return DPERR_INVALIDPLAYER;
        if (state.session == SESSION_PLAYING)
            Writer(OP_DATA).u32(to).raw(data, size).send();
        return DP_OK;
    }

    HRESULT STDMETHODCALLTYPE SetPlayerData(DPID id, LPVOID data, DWORD size, DWORD) {
        if (id != relays[chosen].self)
            return DPERR_INVALIDPLAYER;
        if (size > MAX_PLAYER_DATA)
            return DPERR_SENDTOOBIG;
        if (size == 0)
            return DPERR_INVALIDPARAM;
        if (state.session == SESSION_PLAYING)
            Writer(OP_SET_DATA).raw(data, size).send();
        return DP_OK;
    }

    HRESULT STDMETHODCALLTYPE SetPlayerName(DPID id, LPDPNAME name, DWORD) {
        Player* p = find_player(id);
        if (id != relays[chosen].self || p == 0)
            return DPERR_INVALIDPLAYER;
        *p = make_player(id, name);
        if (state.session == SESSION_PLAYING)
            Writer(OP_SET_NAME).str(p->short_name).str(p->long_name).send();
        return DP_OK;
    }

    // Not used by the game.
    UNSUPPORTED(AddPlayerToGroup, (DPID, DPID))
    UNSUPPORTED(CreateGroup, (LPDPID, LPDPNAME, LPVOID, DWORD, DWORD))
    UNSUPPORTED(DeletePlayerFromGroup, (DPID, DPID))
    UNSUPPORTED(DestroyGroup, (DPID))
    UNSUPPORTED(EnumGroupPlayers, (DPID, LPGUID, LPDPENUMPLAYERSCALLBACK2, LPVOID, DWORD))
    UNSUPPORTED(EnumGroups, (LPGUID, LPDPENUMPLAYERSCALLBACK2, LPVOID, DWORD))
    UNSUPPORTED(GetGroupData, (DPID, LPVOID, LPDWORD, DWORD))
    UNSUPPORTED(GetGroupName, (DPID, LPVOID, LPDWORD))
    UNSUPPORTED(GetPlayerAddress, (DPID, LPVOID, LPDWORD))
    UNSUPPORTED(GetPlayerData, (DPID, LPVOID, LPDWORD, DWORD))
    UNSUPPORTED(Initialize, (LPGUID))
    UNSUPPORTED(SetGroupData, (DPID, LPVOID, DWORD, DWORD))
    UNSUPPORTED(SetGroupName, (DPID, LPDPNAME, DWORD))
    UNSUPPORTED(SetSessionDesc, (LPDPSESSIONDESC2, DWORD))
    UNSUPPORTED(AddGroupToGroup, (DPID, DPID))
    UNSUPPORTED(CreateGroupInGroup, (DPID, LPDPID, LPDPNAME, LPVOID, DWORD, DWORD))
    UNSUPPORTED(DeleteGroupFromGroup, (DPID, DPID))
    UNSUPPORTED(EnumConnections, (LPCGUID, LPDPENUMCONNECTIONSCALLBACK, LPVOID, DWORD))
    UNSUPPORTED(EnumGroupsInGroup, (DPID, LPGUID, LPDPENUMPLAYERSCALLBACK2, LPVOID, DWORD))
    UNSUPPORTED(GetGroupConnectionSettings, (DWORD, DPID, LPVOID, LPDWORD))
    UNSUPPORTED(InitializeConnection, (LPVOID, DWORD))
    UNSUPPORTED(SecureOpen, (LPCDPSESSIONDESC2, DWORD, LPCDPSECURITYDESC, LPCDPCREDENTIALS))
    UNSUPPORTED(SendChatMessage, (DPID, DPID, DWORD, LPDPCHAT))
    UNSUPPORTED(SetGroupConnectionSettings, (DWORD, DPID, LPDPLCONNECTION))
    UNSUPPORTED(StartSession, (DWORD, DPID))
    UNSUPPORTED(GetGroupFlags, (DPID, LPDWORD))
    UNSUPPORTED(GetGroupParent, (DPID, LPDPID))
    UNSUPPORTED(GetPlayerAccount, (DPID, DWORD, LPVOID, LPDWORD))
    UNSUPPORTED(GetPlayerFlags, (DPID, LPDWORD))
};

// DirectPlay's first interface: DirectPlayCreate returns it, the game asks it
// for the third, and EnableNewPlayers asks the third for this one again.
class RelayPlay1 : public IDirectPlay {
  public:
    ULONG refs;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out);
    ULONG STDMETHODCALLTYPE AddRef() { return ++this->refs; }
    ULONG STDMETHODCALLTYPE Release() { return this->refs > 0 ? --this->refs : 0; }
    HRESULT STDMETHODCALLTYPE EnableNewPlayers(BOOL open) { return set_open(open); }

    UNSUPPORTED(AddPlayerToGroup, (DPID, DPID))
    UNSUPPORTED(Close, ())
    UNSUPPORTED(CreatePlayer, (LPDPID, LPSTR, LPSTR, LPHANDLE))
    UNSUPPORTED(CreateGroup, (LPDPID, LPSTR, LPSTR))
    UNSUPPORTED(DeletePlayerFromGroup, (DPID, DPID))
    UNSUPPORTED(DestroyPlayer, (DPID))
    UNSUPPORTED(DestroyGroup, (DPID))
    UNSUPPORTED(EnumGroupPlayers, (DPID, LPDPENUMPLAYERSCALLBACK, LPVOID, DWORD))
    UNSUPPORTED(EnumGroups, (DWORD, LPDPENUMPLAYERSCALLBACK, LPVOID, DWORD))
    UNSUPPORTED(EnumPlayers, (DWORD, LPDPENUMPLAYERSCALLBACK, LPVOID, DWORD))
    UNSUPPORTED(EnumSessions, (LPDPSESSIONDESC, DWORD, LPDPENUMSESSIONSCALLBACK, LPVOID, DWORD))
    UNSUPPORTED(GetCaps, (LPDPCAPS))
    UNSUPPORTED(GetMessageCount, (DPID, LPDWORD))
    UNSUPPORTED(GetPlayerCaps, (DPID, LPDPCAPS))
    UNSUPPORTED(GetPlayerName, (DPID, LPSTR, LPDWORD, LPSTR, LPDWORD))
    UNSUPPORTED(Initialize, (LPGUID))
    UNSUPPORTED(Open, (LPDPSESSIONDESC))
    UNSUPPORTED(Receive, (LPDPID, LPDPID, DWORD, LPVOID, LPDWORD))
    UNSUPPORTED(SaveSession, (LPSTR))
    UNSUPPORTED(Send, (DPID, DPID, DWORD, LPVOID, DWORD))
    UNSUPPORTED(SetPlayerName, (DPID, LPSTR, LPSTR))
};

RelayPlay1 play1;
RelayPlay3 play3;

HRESULT query(REFIID iid, void** out) {
    if (IsEqualGUID(iid, IID_IDirectPlay)) {
        play1.AddRef();
        *out = (IDirectPlay*) &play1;
    } else if (IsEqualGUID(iid, IID_IDirectPlay3A)) {
        play3.AddRef();
        *out = (IDirectPlay3*) &play3;
    } else {
        *out = 0;
        return E_NOINTERFACE;
    }
    return DP_OK;
}

HRESULT RelayPlay3::QueryInterface(REFIID iid, void** out) {
    return query(iid, out);
}

// The relay of the last DirectPlayCreate. The connection screen also creates and
// drops an object for every provider, to test it; only the one the game goes on
// to ask for the third interface is the player's choice.
int created = 0;

HRESULT RelayPlay1::QueryInterface(REFIID iid, void** out) {
    if (IsEqualGUID(iid, IID_IDirectPlay3A))
        choose_relay(created);
    return query(iid, out);
}

// {5D0C8E0B-6F0E-4C39-9A55-2B7D61B2F0A4} is the first relay's; the others add
// their index to its first field.
const GUID first_provider = {0x5d0c8e0b, 0x6f0e, 0x4c39, {0x9a, 0x55, 0x2b, 0x7d, 0x61, 0xb2, 0xf0, 0xa4}};
GUID providers[MAX_RELAYS];  // the game keeps pointers to them

}  // namespace

extern "C" {

HRESULT WINAPI DirectPlayCreate(LPGUID provider, LPDIRECTPLAY* out, IUnknown*) {
    for (int i = 0; provider != 0 && i < relay_socket_count(); ++i) {
        if (IsEqualGUID(*provider, providers[i]))
            created = i;
    }
    return query(IID_IDirectPlay, (void**) out);
}

// The connection screen lists these and preselects the first, unless the name of
// the one used last is still in the list. It asks again when the player has
// chosen, and expects the same order.
HRESULT WINAPI DirectPlayEnumerateA(LPDPENUMDPCALLBACKA callback, LPVOID context) {
    int count = relay_socket_count();
    for (int i = 0; i < count; ++i) {
        connect_relay(i);
        providers[i] = first_provider;
        providers[i].Data1 += i;
        char name[80];  // SPs::Name in com_serv.h
        relay_socket_name(i, name, sizeof(name));
        if (!callback(&providers[i], name, 1, 0, context))
            break;
    }
    return DP_OK;
}

// No lobby programs start the game in a browser.
HRESULT WINAPI DirectPlayLobbyCreateA(LPGUID, LPDIRECTPLAYLOBBYA* out, IUnknown*, LPVOID, DWORD) {
    if (out != 0)
        *out = 0;
    return DPERR_UNAVAILABLE;
}
}

#endif

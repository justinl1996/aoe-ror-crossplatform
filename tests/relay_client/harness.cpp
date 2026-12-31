// Drives port/net/dplay_relay.cpp through DirectPlay's interfaces, the way
// src/com_hand.cpp does. run.mjs loads one instance per player and calls these
// functions; tools/relay_client_test.py builds and runs it all.

#include <windows.h>
#include <initguid.h>
#include <dplay.h>
#include <dplobby.h>

#undef remove
#undef fopen
#include <emscripten.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

// port/linux/crt.cpp, which finds files in any letter case, is not linked here.
FILE* linux_fopen(const char* path, const char* mode) {
    return fopen(path, mode);
}

static IDirectPlay3* play = 0;
static DPID self = 0;
static std::string text;  // the last returned string
static std::vector<GUID> found;
static std::vector<LPGUID> providers;

static BOOL CALLBACK on_provider(LPGUID provider, LPSTR name, DWORD, DWORD, LPVOID) {
    text += text.empty() ? "" : ";";
    text += name;
    providers.push_back(provider);
    // DPEnumCallback in src/com_serv.cpp tests each provider this way.
    IDirectPlay* probe = 0;
    if (DirectPlayCreate(provider, &probe, 0) == DP_OK)
        probe->Release();
    return TRUE;
}

static BOOL CALLBACK on_session(LPCDPSESSIONDESC2 desc, LPDWORD, DWORD flags, LPVOID) {
    if (flags & DPESC_TIMEDOUT)
        return FALSE;
    char line[400];
    snprintf(line, sizeof(line), "%s %d/%d;", desc->lpszSessionNameA, (int) desc->dwCurrentPlayers, (int) desc->dwMaxPlayers);
    text += line;
    found.push_back(desc->guidInstance);
    return TRUE;
}

static BOOL CALLBACK on_player(DPID id, DWORD, LPCDPNAME name, DWORD, LPVOID) {
    char line[400];
    snprintf(line, sizeof(line), "%d=%s/%s;", (int) id, name->lpszShortNameA, name->lpszLongNameA);
    text += line;
    return TRUE;
}

static int add_player(const char* name) {
    DPNAME n;
    memset(&n, 0, sizeof(n));
    n.dwSize = sizeof(n);
    n.lpszShortNameA = (LPSTR) name;
    n.lpszLongNameA = (LPSTR) "info";
    return play->CreatePlayer(&self, &n, 0, 0, 0, 0);
}

extern "C" {

// The connection screen: starts connecting, and returns the providers' names.
EMSCRIPTEN_KEEPALIVE const char* t_providers(void) {
    text = "";
    providers.clear();
    DirectPlayEnumerateA(on_provider, 0);
    return text.c_str();
}

// The player picks a provider. Returns the providers' names.
EMSCRIPTEN_KEEPALIVE const char* t_start(int provider) {
    t_providers();
    IDirectPlay* first = 0;
    if (DirectPlayCreate(providers[provider], &first, 0) != DP_OK || first->QueryInterface(IID_IDirectPlay3A, (void**) &play) != DP_OK)
        return "failed";
    first->Release();
    return text.c_str();
}

EMSCRIPTEN_KEEPALIVE const char* t_sessions(void) {
    text = "";
    found.clear();
    DPSESSIONDESC2 desc;
    memset(&desc, 0, sizeof(desc));
    desc.dwSize = sizeof(desc);
    play->EnumSessions(&desc, 0, on_session, 0, 1);
    return text.c_str();
}

EMSCRIPTEN_KEEPALIVE int t_create(const char* title, const char* name, int max) {
    DPSESSIONDESC2 desc;
    memset(&desc, 0, sizeof(desc));
    desc.dwSize = sizeof(desc);
    desc.dwMaxPlayers = max;
    desc.lpszSessionNameA = (LPSTR) title;
    int result = play->Open(&desc, DPOPEN_CREATE);
    return result != DP_OK ? result : add_player(name);
}

// index: into the last t_sessions.
EMSCRIPTEN_KEEPALIVE int t_join(int index, const char* name) {
    DPSESSIONDESC2 desc;
    memset(&desc, 0, sizeof(desc));
    desc.dwSize = sizeof(desc);
    desc.guidInstance = found[index];
    int result = play->Open(&desc, DPOPEN_JOIN);
    return result != DP_OK ? result : add_player(name);
}

EMSCRIPTEN_KEEPALIVE int t_self(void) { return (int) self; }

EMSCRIPTEN_KEEPALIVE const char* t_players(void) {
    text = "";
    play->EnumPlayers(0, on_player, 0, 0);
    return text.c_str();
}

// As TCommunications_Handler::UpdatePlayer: the size, then the name.
EMSCRIPTEN_KEEPALIVE const char* t_name_of(int id) {
    DWORD size = 0;
    play->GetPlayerName(id, 0, &size);
    std::vector<char> data(size + 1);
    int result = play->GetPlayerName(id, &data[0], &size);
    text = result == DPERR_INVALIDPLAYER ? "invalid" : result != DP_OK ? "error" : ((DPNAME*) &data[0])->lpszShortNameA;
    return text.c_str();
}

EMSCRIPTEN_KEEPALIVE const char* t_session_desc(void) {
    DWORD size = 0xCCCCCCCC;  // the game does not initialize it
    if (play->GetSessionDesc(0, &size) != DPERR_BUFFERTOOSMALL)
        return "error";
    std::vector<char> data(size);
    if (play->GetSessionDesc(&data[0], &size) != DP_OK)
        return "error";
    DPSESSIONDESC2* desc = (DPSESSIONDESC2*) &data[0];
    char line[400];
    snprintf(line, sizeof(line), "%s %d/%d", desc->lpszSessionNameA, (int) desc->dwCurrentPlayers, (int) desc->dwMaxPlayers);
    text = line;
    return text.c_str();
}

EMSCRIPTEN_KEEPALIVE int t_send(int to, const char* data, int size) { return play->Send(self, to, 0, (void*) data, size); }

EMSCRIPTEN_KEEPALIVE int t_set_data(const char* data, int size) { return play->SetPlayerData(self, (void*) data, size, 2); }

EMSCRIPTEN_KEEPALIVE int t_set_name(const char* name) {
    DPNAME n;
    memset(&n, 0, sizeof(n));
    n.dwSize = sizeof(n);
    n.lpszShortNameA = (LPSTR) name;
    return play->SetPlayerName(self, &n, 2);
}

// As TCommunications_Handler::EnableNewPlayers: through the first interface.
EMSCRIPTEN_KEEPALIVE int t_enable_new(int enable) {
    IDirectPlay* first = 0;
    if (play->QueryInterface(IID_IDirectPlay, (void**) &first) != DP_OK)
        return -1;
    int result = first->EnableNewPlayers(enable);
    first->Release();
    return result;
}

// The next message, as GetDPLAYMessages takes it: "" for none.
EMSCRIPTEN_KEEPALIVE const char* t_receive(void) {
    static char buffer[4001];
    DPID from = 0, to = 0;
    DWORD count = 0, size = 4000;
    play->GetMessageCount(self, &count);
    int result = play->Receive(&from, &to, DPRECEIVE_PEEK, 0, &size);
    if (result == DPERR_NOMESSAGES)
        return count == 0 ? "" : "count without message";
    DWORD peeked = size;
    size = 4000;
    if (result != DPERR_BUFFERTOOSMALL || play->Receive(&from, &to, DPRECEIVE_ALL, buffer, &size) != DP_OK || size != peeked)
        return "error";
    buffer[size] = 0;
    char line[4200];
    if (from != DPID_SYSMSG) {
        snprintf(line, sizeof(line), "data %d>%d %s", (int) from, (int) to, size > 100 ? "large" : buffer);
        if (size > 100)
            snprintf(line + strlen(line), 20, " %d", (int) size);
    } else {
        switch (((DPMSG_GENERIC*) buffer)->dwType) {
            case DPSYS_CREATEPLAYERORGROUP: {
                DPMSG_CREATEPLAYERORGROUP* m = (DPMSG_CREATEPLAYERORGROUP*) buffer;
                snprintf(line, sizeof(line), "created %d %s/%s", (int) m->dpId, m->dpnName.lpszShortNameA, m->dpnName.lpszLongNameA);
                break;
            }
            case DPSYS_DESTROYPLAYERORGROUP:
                snprintf(line, sizeof(line), "destroyed %d", (int) ((DPMSG_DESTROYPLAYERORGROUP*) buffer)->dpId);
                break;
            case DPSYS_SETPLAYERORGROUPNAME: {
                DPMSG_SETPLAYERORGROUPNAME* m = (DPMSG_SETPLAYERORGROUPNAME*) buffer;
                snprintf(line, sizeof(line), "renamed %d %s", (int) m->dpId, m->dpnName.lpszShortNameA);
                break;
            }
            case DPSYS_SETPLAYERORGROUPDATA: {
                DPMSG_SETPLAYERORGROUPDATA* m = (DPMSG_SETPLAYERORGROUPDATA*) buffer;
                bool inside = (char*) m->lpData > buffer && (char*) m->lpData + m->dwDataSize <= buffer + size;
                snprintf(
                    line, sizeof(line), "options %d %.*s", (int) m->dpId, inside ? (int) m->dwDataSize : 7,
                    inside ? (char*) m->lpData : "outside"
                );
                break;
            }
            case DPSYS_HOST:
                snprintf(line, sizeof(line), "host");
                break;
            case DPSYS_SESSIONLOST:
                snprintf(line, sizeof(line), "lost");
                break;
            default:
                snprintf(line, sizeof(line), "unknown");
        }
    }
    text = line;
    return text.c_str();
}

EMSCRIPTEN_KEEPALIVE int t_destroy(void) { return play->DestroyPlayer(self); }
EMSCRIPTEN_KEEPALIVE int t_close(void) { return play->Close(); }

// The game releases the interface on leaving multiplayer.
EMSCRIPTEN_KEEPALIVE void t_release(void) {
    play->Release();
    play = 0;
}
}

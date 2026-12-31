// The relay connections of the browser build: WebSockets.
//
// The page lists the relays in Module.relays (port/web/shell.html), each with a
// label and a url.

#if defined(AOE_WEB) && !defined(__wasm64__)

#include "relay_socket.h"

#include <emscripten.h>
#include <emscripten/websocket.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static EMSCRIPTEN_WEBSOCKET_T sockets[MAX_RELAYS];

// clang-format off
EM_JS_DEPS(relay_socket, "$stringToNewUTF8");
EM_JS(int, relay_count, (void), {
    return (Module.relays || []).length;
});
EM_JS(char*, relay_url, (int relay), {
    return stringToNewUTF8(Module.relays[relay].url);
});
// The game's fonts have one byte per character.
EM_JS(void, relay_label, (int relay, char* name, int size), {
    const label = Array.from(Module.relays[relay].label).slice(0, size - 1);
    label.forEach((c, i) => {
        const code = c.codePointAt(0);
        HEAPU8[name + i] = (code >= 32 && code < 127) || (code >= 160 && code < 256) ? code : 63;
    });
    HEAPU8[name + label.length] = 0;
});
// clang-format on

static bool on_open(int, const EmscriptenWebSocketOpenEvent* event, void* data) {
    int relay = (int) (intptr_t) data;
    if (event->socket == sockets[relay])
        relay_on_open(relay);
    return true;
}

static bool on_message(int, const EmscriptenWebSocketMessageEvent* event, void* data) {
    int relay = (int) (intptr_t) data;
    if (event->socket == sockets[relay] && !event->isText)
        relay_on_frame(relay, event->data, (int) event->numBytes);
    return true;
}

// A failed connection reports an error and, in browsers, then closes. Whichever
// comes first ends it.
static bool on_error(int, const EmscriptenWebSocketErrorEvent* event, void* data) {
    int relay = (int) (intptr_t) data;
    if (event->socket == sockets[relay]) {
        fprintf(stderr, "Multiplayer relay %d: connection failed\n", relay + 1);
        relay_socket_close(relay);
        relay_on_close(relay);
    }
    return true;
}

static bool on_close(int, const EmscriptenWebSocketCloseEvent* event, void* data) {
    int relay = (int) (intptr_t) data;
    if (event->socket == sockets[relay]) {
        fprintf(
            stderr, "Multiplayer relay %d: connection closed (%d) %s\n", relay + 1, (int) event->code, event->reason
        );
        relay_socket_close(relay);
        relay_on_close(relay);
    }
    return true;
}

int relay_socket_count(void) {
    int count = relay_count();
    return count < MAX_RELAYS ? count : MAX_RELAYS;
}

void relay_socket_name(int relay, char* name, int size) {
    relay_label(relay, name, size);
}

int relay_socket_connect(int relay) {
    if (relay < 0 || relay >= relay_socket_count())
        return 0;
    if (sockets[relay] != 0)
        return 1;
    char* url = relay_url(relay);
    EmscriptenWebSocketCreateAttributes attributes;
    emscripten_websocket_init_create_attributes(&attributes);
    attributes.url = url;
    EMSCRIPTEN_WEBSOCKET_T made = emscripten_websocket_new(&attributes);
    if (made > 0) {
        void* data = (void*) (intptr_t) relay;
        sockets[relay] = made;
        emscripten_websocket_set_onopen_callback(made, data, on_open);
        emscripten_websocket_set_onmessage_callback(made, data, on_message);
        emscripten_websocket_set_onerror_callback(made, data, on_error);
        emscripten_websocket_set_onclose_callback(made, data, on_close);
    }
    free(url);
    return sockets[relay] != 0;
}

// Deleting a socket also removes its callbacks.
void relay_socket_close(int relay) {
    EMSCRIPTEN_WEBSOCKET_T socket = sockets[relay];
    if (socket == 0)
        return;
    sockets[relay] = 0;
    emscripten_websocket_close(socket, 1000, 0);
    emscripten_websocket_delete(socket);
}

int relay_socket_send(int relay, const void* data, int size) {
    return sockets[relay] != 0
        && emscripten_websocket_send_binary(sockets[relay], (void*) data, (unsigned int) size)
        == EMSCRIPTEN_RESULT_SUCCESS;
}

#endif

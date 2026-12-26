// The relay connection of the browser build: a WebSocket.
//
// The page gives the address in Module.relayUrl (port/web/shell.html).

#if defined(AOE_WEB) && !defined(__wasm64__)

#include "relay_socket.h"

#include <emscripten.h>
#include <emscripten/websocket.h>
#include <stdio.h>
#include <stdlib.h>

static EMSCRIPTEN_WEBSOCKET_T relay_socket = 0;

// clang-format off
EM_JS_DEPS(relay_socket, "$stringToNewUTF8");
EM_JS(char*, relay_url, (void), {
    return stringToNewUTF8(Module.relayUrl || "");
});
// clang-format on

static bool on_open(int, const EmscriptenWebSocketOpenEvent* event, void*) {
    if (event->socket == relay_socket)
        relay_on_open();
    return true;
}

static bool on_message(int, const EmscriptenWebSocketMessageEvent* event, void*) {
    if (event->socket == relay_socket && !event->isText)
        relay_on_frame(event->data, (int) event->numBytes);
    return true;
}

// A failed connection reports an error and, in browsers, then closes. Whichever
// comes first ends it.
static void ended(EMSCRIPTEN_WEBSOCKET_T socket) {
    if (socket != relay_socket)
        return;
    relay_socket = 0;
    emscripten_websocket_close(socket, 1000, 0);
    emscripten_websocket_delete(socket);
    relay_on_close();
}

static bool on_error(int, const EmscriptenWebSocketErrorEvent* event, void*) {
    if (event->socket == relay_socket)
        fprintf(stderr, "Multiplayer relay: connection failed\n");
    ended(event->socket);
    return true;
}

static bool on_close(int, const EmscriptenWebSocketCloseEvent* event, void*) {
    if (event->socket == relay_socket)
        fprintf(stderr, "Multiplayer relay: connection closed (%d) %s\n", (int) event->code, event->reason);
    ended(event->socket);
    return true;
}

int relay_socket_connect(void) {
    if (relay_socket != 0)
        return 1;
    char* url = relay_url();
    if (url[0] != 0) {
        EmscriptenWebSocketCreateAttributes attributes;
        emscripten_websocket_init_create_attributes(&attributes);
        attributes.url = url;
        EMSCRIPTEN_WEBSOCKET_T made = emscripten_websocket_new(&attributes);
        if (made > 0) {
            relay_socket = made;
            emscripten_websocket_set_onopen_callback(made, 0, on_open);
            emscripten_websocket_set_onmessage_callback(made, 0, on_message);
            emscripten_websocket_set_onerror_callback(made, 0, on_error);
            emscripten_websocket_set_onclose_callback(made, 0, on_close);
        }
    }
    free(url);
    return relay_socket != 0;
}

int relay_socket_send(const void* data, int size) {
    return relay_socket != 0
        && emscripten_websocket_send_binary(relay_socket, (void*) data, (unsigned int) size) == EMSCRIPTEN_RESULT_SUCCESS;
}

#endif

// The one connection to the multiplayer relay (server/relay/README.md), as
// dplay_relay.cpp uses it. Another platform can supply its own socket.
#ifndef PORT_NET_RELAY_SOCKET_H
#define PORT_NET_RELAY_SOCKET_H

// Start connecting. Returns 0 if that failed at once; otherwise
// relay_on_open or relay_on_close follows.
int relay_socket_connect(void);
int relay_socket_send(const void* data, int size);

// Called by the socket, on the game's thread and never from inside a game
// function: dplay_relay.cpp only records what arrived.
void relay_on_open(void);
void relay_on_frame(const unsigned char* data, int size);
void relay_on_close(void);

#endif

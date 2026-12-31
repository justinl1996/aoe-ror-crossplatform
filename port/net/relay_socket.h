// The connections to the multiplayer relays (server/relay/README.md), at most
// one to each, as dplay_relay.cpp uses them. Another platform can supply its own socket.
#ifndef PORT_NET_RELAY_SOCKET_H
#define PORT_NET_RELAY_SOCKET_H

enum { MAX_RELAYS = 16 };

// The relays to offer, best first: at most MAX_RELAYS. The list never changes
// while the game runs. Other functions take an index into it.
int relay_socket_count(void);
void relay_socket_name(int relay, char* name, int size);

// Start connecting, unless that is done. Returns 0 if it failed at once;
// otherwise relay_on_open or relay_on_close follows.
int relay_socket_connect(int relay);
// Ends the connection, if any, without a call to relay_on_close.
void relay_socket_close(int relay);
int relay_socket_send(int relay, const void* data, int size);

// Called by the socket, on the game's thread and never from inside a game
// function: dplay_relay.cpp only records what arrived.
void relay_on_open(int relay);
void relay_on_frame(int relay, const unsigned char* data, int size);
void relay_on_close(int relay);

#endif

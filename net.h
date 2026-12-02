#pragma once
// Networking helpers shared by the client and the server.
#include <string>

// Send the whole string (send() may write only part of it).
// Returns false if the connection is dead or the send timed out.
bool send_all(int fd, const std::string &s);

// Read one '\n'-terminated line into `line` (without the '\n').
// TCP is a byte stream, so `buf` keeps leftover bytes between calls
// (one buffer per connection). Returns false if the peer closed or on error.
bool recv_line(int fd, std::string &buf, std::string &line);

// Client: open a TCP connection to host:port. `host` may be an IP or a name
// like "localhost". Returns the socket, or -1 on failure (error printed).
int connect_to(const std::string &host, int port);

// Server: create a socket listening on every interface at `port`.
// Returns the socket, or -1 on failure (error printed).
int listen_on(int port);

// Server: print each IPv4 address of this machine, so users know what to
// type after `connect`.
void print_addresses();

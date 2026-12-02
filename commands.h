#pragma once
// Command handling: login and the chat commands a client can send.
#include <string>

// Check `name` and register the client as online. Sends any unread messages.
// On failure the client is told why and false is returned.
bool try_login(int fd, const std::string &ip, const std::string &name);

// Run one command line from logged-in user `user`.
// Returns false when the client asked to disconnect ("shutdown").
bool handle_command(const std::string &user, int fd, const std::string &line);

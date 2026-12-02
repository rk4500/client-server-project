#pragma once
// Threading and shared server state: one thread per connected client.
#include <map>
#include <mutex>
#include <string>

// ONE mutex protects: the online map, the database, and every send() to a
// client socket. Simple and easy to reason about; the trade-off is that all
// clients take turns on it. Defined in session.cpp.
extern std::mutex g_mu;
extern std::map<std::string, int> g_online; // username -> socket fd

// Print a line to the server console (thread-safe).
void log_event(const std::string &s);

// Start a thread that serves the client on socket `fd`.
void start_client_thread(int fd, const std::string &ip);

// Tell every client the server is stopping, disconnect them, and wait
// (up to 5 seconds) for their threads to finish.
void shutdown_all_clients();

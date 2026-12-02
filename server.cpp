// Chat server entry point: signals, accept loop, shutdown.
// Build: make
// Run:   ./build/server [port]        (Ctrl+C to shut down)
#include "db.h"
#include "net.h"
#include "session.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>

#include <cstdlib>
#include <iostream>

// The only users allowed to log in. Loaded into the users table at startup,
// so editing this list (and restarting) is how you add or remove users.
static const std::vector<std::string> VALID_USERS = {"krish", "bob", "carol",
                                                     "dave",  "eve", "frank"};

// Set by the signal handler, checked by the accept loop.
// volatile sig_atomic_t is the only type that is safe to write in a handler.
static volatile sig_atomic_t g_stop = 0;
static void on_signal(int) { g_stop = 1; }

int main(int argc, char **argv) {
  int port = (argc > 1) ? std::atoi(argv[1]) : 8080;

  struct sigaction sa{};
  sa.sa_handler = on_signal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGINT, &sa, nullptr); // Ctrl+C
  sigaction(SIGTERM, &sa, nullptr);
  signal(SIGPIPE, SIG_IGN); // writing to a closed socket: get an error, not death

  if (!db_open("chat.db", VALID_USERS))
    return 1;

  int server_fd = listen_on(port);
  if (server_fd < 0)
    return 1;
  std::cout << "Chat server listening on port " << port
            << " (Ctrl+C to stop)\n";
  print_addresses();

  // poll() with a timeout lets us re-check g_stop twice a second,
  // instead of being stuck inside a blocking accept().
  while (!g_stop) {
    pollfd pfd{server_fd, POLLIN, 0};
    if (poll(&pfd, 1, 500) <= 0)
      continue;

    sockaddr_in client_addr{};
    socklen_t len = sizeof(client_addr);
    int cfd = accept(server_fd, (sockaddr *)&client_addr, &len);
    if (cfd < 0)
      continue;
    char ip[INET_ADDRSTRLEN] = "?";
    inet_ntop(AF_INET, &client_addr.sin_addr, ip, sizeof(ip));
    start_client_thread(cfd, ip);
  }

  // ---- graceful shutdown
  std::cout << "\nShutting down...\n";
  close(server_fd); // stop accepting new clients
  shutdown_all_clients();
  db_close();
  std::cout << "Bye.\n";
}

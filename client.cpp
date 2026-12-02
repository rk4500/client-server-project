// Chat client: one thread reads the keyboard, one thread prints server output,
// so incoming messages appear even while you are typing.
// Build: g++ -std=c++17 -pthread client.cpp -o client
// Run:   ./client [port]     then type: connect <server IP> <username>
#include "common.h"

#include <netdb.h>
#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>

// Set when the user types "shutdown", so the receiver thread knows the
// disconnect was on purpose and stays quiet.
static std::atomic<bool> g_quitting{false};

// Open a TCP connection to host:port. `host` can be an IP ("192.168.1.5")
// or a name ("localhost"); getaddrinfo() turns either into an address.
// Returns the socket, or -1 on failure.
static int connect_to(const std::string &host, int port) {
  addrinfo hints{};
  hints.ai_family = AF_INET; // IPv4, same as the server
  hints.ai_socktype = SOCK_STREAM;
  addrinfo *res = nullptr;
  int rc = getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints,
                       &res);
  if (rc != 0) {
    std::cerr << "Bad address '" << host << "': " << gai_strerror(rc) << "\n";
    return -1;
  }

  int sock = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
  if (sock < 0) {
    perror("socket");
  } else if (connect(sock, res->ai_addr, res->ai_addrlen) < 0) {
    perror("connect");
    close(sock);
    sock = -1;
  }
  freeaddrinfo(res);
  return sock;
}

int main(int argc, char **argv) {
  int port = (argc > 1) ? std::atoi(argv[1]) : 8080;
  std::string line;

  // ---- phase 1: wait for "connect <server IP> <username>"
  int sock = -1;
  std::cout << "Usage: connect <server IP> <username>\n";
  while (sock < 0) {
    if (!std::getline(std::cin, line))
      return 0; // stdin closed before connecting
    std::istringstream iss(line);
    std::string cmd, ip, user;
    iss >> cmd >> ip >> user;

    if (cmd == "shutdown")
      return 0;
    if (cmd != "connect" || user.empty()) {
      std::cout << "Usage: connect <server IP> <username>\n";
      continue;
    }
    sock = connect_to(ip, port);
    if (sock >= 0 && !send_all(sock, user + "\n")) { // first line = username
      close(sock);
      sock = -1;
    }
  }

  // ---- phase 2: receiver thread prints whatever the server sends. If the
  // server closes the connection (bad login, server shutdown), we exit.
  std::thread([sock] {
    char buf[1024];
    ssize_t n;
    while ((n = recv(sock, buf, sizeof(buf), 0)) > 0) {
      std::cout.write(buf, n);
      std::cout.flush();
    }
    if (!g_quitting) {
      std::cout << "[disconnected from server]\n" << std::flush;
      std::_Exit(0);
    }
  }).detach();

  // Main thread: send each typed command to the server.
  while (std::getline(std::cin, line)) {
    if (line == "shutdown")
      g_quitting = true;
    if (!send_all(sock, line + "\n") || g_quitting)
      break;
  }
  g_quitting = true;
  shutdown(sock, SHUT_RDWR);
  close(sock);
  std::cout << "Disconnected. Bye.\n";
}

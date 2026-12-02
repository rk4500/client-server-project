// Chat client: one thread reads the keyboard, one thread prints server output,
// so incoming messages appear even while you are typing.
// Build: g++ -std=c++17 -pthread client.cpp -o client
// Run:   ./client [host] [port]
#include "common.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <unistd.h>

#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

int main(int argc, char **argv) {
  const char *host = (argc > 1) ? argv[1] : "127.0.0.1";
  int port = (argc > 2) ? std::atoi(argv[2]) : 8080;

  int sock = socket(AF_INET, SOCK_STREAM, 0);
  if (sock < 0) {
    perror("socket");
    return 1;
  }

  sockaddr_in server{};
  server.sin_family = AF_INET;
  server.sin_port = htons(static_cast<uint16_t>(port));
  if (inet_pton(AF_INET, host, &server.sin_addr) != 1) {
    std::cerr << "Bad address: " << host << "\n";
    return 1;
  }
  if (connect(sock, (sockaddr *)&server, sizeof(server)) < 0) {
    perror("connect");
    return 1;
  }

  // Receiver thread: print whatever the server sends, exit when it closes.
  std::thread([sock] {
    char buf[1024];
    ssize_t n;
    while ((n = recv(sock, buf, sizeof(buf), 0)) > 0) {
      std::cout.write(buf, n);
      std::cout.flush();
    }
    std::cout << "\n[disconnected from server]\n" << std::flush;
    std::_Exit(0);
  }).detach();

  // Main thread: send each typed line to the server.
  std::string line;
  while (std::getline(std::cin, line)) {
    if (!send_all(sock, line + "\n"))
      break;
    if (line == "quit")
      break;
  }
  shutdown(sock, SHUT_RDWR);
  close(sock);
}

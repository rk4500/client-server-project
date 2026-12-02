// Networking: socket setup and line-based send/receive.
#include "net.h"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <iostream>
#include <string>

// Linux: MSG_NOSIGNAL makes send() on a closed socket return an error instead
// of raising SIGPIPE (which would kill the process). macOS doesn't have this
// flag, so there we pass 0 and both programs ignore SIGPIPE in main() instead.
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

bool send_all(int fd, const std::string &s) {
  size_t total = 0;
  while (total < s.size()) {
    ssize_t n = send(fd, s.data() + total, s.size() - total, MSG_NOSIGNAL);
    if (n < 0) {
      if (errno == EINTR)
        continue;   // interrupted by a signal, retry
      return false; // dead connection or send timeout
    }
    total += static_cast<size_t>(n);
  }
  return true;
}

bool recv_line(int fd, std::string &buf, std::string &line) {
  const size_t MAX_LINE = 4096; // protect against endless lines
  while (true) {
    size_t pos = buf.find('\n');
    if (pos != std::string::npos) {
      line = buf.substr(0, pos);
      buf.erase(0, pos + 1);
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      return true;
    }
    if (buf.size() > MAX_LINE)
      return false;
    char tmp[1024];
    ssize_t n = recv(fd, tmp, sizeof(tmp), 0);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return false; // 0 = peer closed, <0 = error
    buf.append(tmp, static_cast<size_t>(n));
  }
}

int connect_to(const std::string &host, int port) {
  // getaddrinfo() turns "192.168.1.5" or "localhost" into an address.
  addrinfo hints{};
  hints.ai_family = AF_INET; // IPv4, same as the server
  hints.ai_socktype = SOCK_STREAM;
  addrinfo *res = nullptr;
  int rc =
      getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res);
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

int listen_on(int port) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    perror("socket");
    return -1;
  }
  // Allow restarting the server right away on the same port.
  int opt = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = INADDR_ANY; // every network interface
  addr.sin_port = htons(static_cast<uint16_t>(port));
  if (bind(fd, (sockaddr *)&addr, sizeof(addr)) < 0) {
    perror("bind");
    close(fd);
    return -1;
  }
  if (listen(fd, 10) < 0) {
    perror("listen");
    close(fd);
    return -1;
  }
  return fd;
}

// We bind to INADDR_ANY (0.0.0.0) = every interface, so there is no single
// "server address". List each interface's IPv4 address instead.
void print_addresses() {
  ifaddrs *list = nullptr;
  if (getifaddrs(&list) != 0)
    return;
  std::cout << "Clients can connect to:\n";
  for (ifaddrs *i = list; i != nullptr; i = i->ifa_next) {
    if (i->ifa_addr == nullptr || i->ifa_addr->sa_family != AF_INET)
      continue;
    char ip[INET_ADDRSTRLEN];
    auto *a = reinterpret_cast<sockaddr_in *>(i->ifa_addr);
    inet_ntop(AF_INET, &a->sin_addr, ip, sizeof(ip));
    std::cout << "  " << ip << "  (" << i->ifa_name << ")\n";
  }
  freeifaddrs(list);
}

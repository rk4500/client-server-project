#pragma once
// Shared helpers for client and server.
#include <cerrno>
#include <string>
#include <sys/socket.h>
#include <sys/types.h>

// Send the whole string, looping because send() may write only part of it.
inline bool send_all(int fd, const std::string &s) {
  size_t total = 0;
  while (total < s.size()) {
    ssize_t n = send(fd, s.data() + total, s.size() - total, MSG_NOSIGNAL);
    if (n < 0) {
      if (errno == EINTR)
        continue;   // interrupted, retry
      return false; // dead connection or send timeout
    }
    total += static_cast<size_t>(n);
  }
  return true;
}

// TCP is a byte stream, so we frame messages with '\n'.
// `buf` keeps leftover bytes between calls (one buffer per connection).
// Returns false if the peer closed the connection or an error occurred.
inline bool recv_line(int fd, std::string &buf, std::string &line) {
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

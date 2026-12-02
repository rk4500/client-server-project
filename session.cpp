// Threading: per-client threads, shared state, and shutdown coordination.
#include "session.h"

#include "commands.h"
#include "net.h"

#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <iostream>
#include <set>
#include <thread>

std::mutex g_mu;
std::map<std::string, int> g_online;

// Private to this file (static), also protected by g_mu.
static std::set<int> g_fds;  // every open client socket, logged in or not
static int g_active = 0;     // number of running client threads
static std::condition_variable g_cv; // signalled when a client thread ends

// Console log has its own mutex so lines from different threads don't
// interleave. Lock order is always g_mu -> g_log_mu (never the reverse).
static std::mutex g_log_mu;

void log_event(const std::string &s) {
  std::lock_guard<std::mutex> lk(g_log_mu);
  std::cout << "[log] " << s << std::endl;
}

static void handle_client(int fd, std::string ip) {
  // Bound how long a stuck client can block our sends (we send under g_mu).
  timeval tv{5, 0};
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

  // First line from the client is the username.
  std::string inbuf, line, user;
  if (recv_line(fd, inbuf, line) && try_login(fd, ip, line))
    user = line;

  // Command loop: runs until the client disconnects or sends "shutdown".
  while (!user.empty() && recv_line(fd, inbuf, line))
    if (!handle_command(user, fd, line))
      break;

  // Cleanup: remove from shared state BEFORE closing, under the lock,
  // so no other thread can send() to a closed (or reused) fd.
  {
    std::lock_guard<std::mutex> lk(g_mu);
    if (!user.empty()) {
      g_online.erase(user);
      log_event(user + " disconnected (" + std::to_string(g_online.size()) +
                " online)");
    }
    g_fds.erase(fd);
    close(fd);
    --g_active;
  }
  g_cv.notify_all();
}

void start_client_thread(int fd, const std::string &ip) {
  {
    std::lock_guard<std::mutex> lk(g_mu);
    g_fds.insert(fd);
    ++g_active; // counted before the thread starts, so shutdown can't miss it
  }
  std::thread(handle_client, fd, ip).detach();
}

void shutdown_all_clients() {
  std::unique_lock<std::mutex> lk(g_mu);
  for (int fd : g_fds) {
    send_all(fd, "Server shutting down...\n");
    // Wakes the thread blocked in recv() (it returns 0), so it cleans up.
    shutdown(fd, SHUT_RDWR);
  }
  // wait_for releases g_mu while waiting, so client threads can finish.
  g_cv.wait_for(lk, std::chrono::seconds(5), [] { return g_active == 0; });
}

// Chat server: thread-per-client, SQLite for message storage.
// Build: g++ -std=c++17 -pthread server.cpp -lsqlite3 -o server
// Run:   ./server [port]        (Ctrl+C to shut down)
#include "common.h"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sqlite3.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <vector>

// The only users allowed to log in. Loaded into the users table at startup,
// so editing this list (and restarting) is how you add or remove users.
static const char *const VALID_USERS[] = {"krish", "bob", "carol",
                                          "dave",  "eve", "frank"};

// ---------------------------------------------------------------- shared state
// ONE mutex protects: the online map, the fd set, the active-thread counter,
// the database, and every send() to a client socket. Simple and easy to justify
// for a small project; the trade-off is that all clients take turns on it.
static std::mutex g_mu;
static std::condition_variable g_cv;
static std::map<std::string, int> g_online; // username -> socket fd
static std::set<int> g_fds;                 // every open client socket
static int g_active = 0;                    // running client threads
static sqlite3 *g_db = nullptr;
static volatile sig_atomic_t g_stop = 0;

static void on_signal(int) { g_stop = 1; }

// Server console log. Has its own mutex so lines from different threads don't
// interleave. Lock order is always g_mu -> g_log_mu (never the reverse).
static std::mutex g_log_mu;
static void log_event(const std::string &s) {
  std::lock_guard<std::mutex> lk(g_log_mu);
  std::cout << "[log] " << s << std::endl;
}

// ------------------------------------------------------------------- database
struct Msg {
  sqlite3_int64 id;
  std::string sender, body, sent_at;
};

// RAII wrapper so prepared statements are always finalized.
struct Stmt {
  sqlite3_stmt *s = nullptr;
  explicit Stmt(const char *sql) {
    if (sqlite3_prepare_v2(g_db, sql, -1, &s, nullptr) != SQLITE_OK)
      std::cerr << "SQL error: " << sqlite3_errmsg(g_db) << "\n";
  }
  ~Stmt() { sqlite3_finalize(s); }
  void bind(int i, const std::string &v) {
    sqlite3_bind_text(s, i, v.c_str(), -1, SQLITE_TRANSIENT);
  }
  std::string text(int col) {
    const unsigned char *t = sqlite3_column_text(s, col);
    return t ? reinterpret_cast<const char *>(t) : "";
  }
};

static void db_init() {
  if (sqlite3_open("chat.db", &g_db) != SQLITE_OK) {
    std::cerr << "Cannot open database: " << sqlite3_errmsg(g_db) << "\n";
    std::exit(1);
  }
  const char *schema =
      "CREATE TABLE IF NOT EXISTS users ("
      "  username TEXT PRIMARY KEY);"
      "CREATE TABLE IF NOT EXISTS messages ("
      "  id        INTEGER PRIMARY KEY AUTOINCREMENT,"
      "  sender    TEXT NOT NULL,"
      "  recipient TEXT NOT NULL,"
      "  body      TEXT NOT NULL,"
      "  sent_at   TEXT DEFAULT CURRENT_TIMESTAMP,"
      "  delivered INTEGER NOT NULL DEFAULT 0);" // 0 = pending, 1 = delivered
      "CREATE INDEX IF NOT EXISTS idx_pending ON messages(recipient, "
      "delivered);"
      // VALID_USERS is the single source of truth: reload it every start.
      "DELETE FROM users;";
  char *err = nullptr;
  if (sqlite3_exec(g_db, schema, nullptr, nullptr, &err) != SQLITE_OK) {
    std::cerr << "Schema error: " << err << "\n";
    sqlite3_free(err);
    std::exit(1);
  }
  for (const char *u : VALID_USERS) {
    Stmt q("INSERT INTO users(username) VALUES(?)");
    q.bind(1, u);
    sqlite3_step(q.s);
  }
}

static bool db_user_exists(const std::string &u) {
  Stmt q("SELECT 1 FROM users WHERE username=?");
  q.bind(1, u);
  return sqlite3_step(q.s) == SQLITE_ROW;
}

// Returns the new message id, or -1 if the insert failed.
static sqlite3_int64 db_store(const std::string &from, const std::string &to,
                              const std::string &body) {
  Stmt q("INSERT INTO messages(sender, recipient, body) VALUES(?,?,?)");
  q.bind(1, from);
  q.bind(2, to);
  q.bind(3, body);
  if (sqlite3_step(q.s) != SQLITE_DONE)
    return -1;
  return sqlite3_last_insert_rowid(g_db);
}

static void db_mark_delivered(sqlite3_int64 id) {
  Stmt q("UPDATE messages SET delivered=1 WHERE id=?");
  sqlite3_bind_int64(q.s, 1, id);
  sqlite3_step(q.s);
}

// Messages sent to `user` while they were offline, oldest first.
static std::vector<Msg> db_pending(const std::string &user) {
  std::vector<Msg> out;
  Stmt q("SELECT id, sender, body FROM messages "
         "WHERE recipient=? AND delivered=0 ORDER BY id");
  q.bind(1, user);
  while (sqlite3_step(q.s) == SQLITE_ROW)
    out.push_back({sqlite3_column_int64(q.s, 0), q.text(1), q.text(2), ""});
  return out;
}

// Every message exchanged between `a` and `b` (both directions), oldest first.
static std::vector<Msg> db_history(const std::string &a, const std::string &b) {
  std::vector<Msg> out;
  Stmt q("SELECT id, sender, body, datetime(sent_at, 'localtime') "
         "FROM messages "
         "WHERE (sender=?1 AND recipient=?2) OR (sender=?2 AND recipient=?1) "
         "ORDER BY id");
  q.bind(1, a);
  q.bind(2, b);
  while (sqlite3_step(q.s) == SQLITE_ROW)
    out.push_back(
        {sqlite3_column_int64(q.s, 0), q.text(1), q.text(2), q.text(3)});
  return out;
}

// Deletes every message between `a` and `b`. Returns how many were removed.
static int db_delete_conversation(const std::string &a, const std::string &b) {
  Stmt q("DELETE FROM messages "
         "WHERE (sender=?1 AND recipient=?2) OR (sender=?2 AND recipient=?1)");
  q.bind(1, a);
  q.bind(2, b);
  if (sqlite3_step(q.s) != SQLITE_DONE)
    return -1;
  return sqlite3_changes(g_db);
}

// ------------------------------------------------------------ chat operations
// "_locked" functions require the caller to already hold g_mu.

// If `to` is online, push the message to them and mark it delivered.
static bool deliver_if_online_locked(const std::string &to, const Msg &m) {
  auto it = g_online.find(to);
  if (it == g_online.end())
    return false;
  if (!send_all(it->second, "Message from " + m.sender + ": " + m.body + "\n"))
    return false;
  db_mark_delivered(m.id);
  return true;
}

// Send a reply to our own client (takes the lock itself).
static void reply(int fd, const std::string &s) {
  std::lock_guard<std::mutex> lk(g_mu);
  send_all(fd, s);
}

// Shared check for commands that take a <user> argument. Sends the error to
// the client and returns false if `other` is not usable.
static bool check_other_user_locked(const std::string &me, int fd,
                                    const std::string &other,
                                    const std::string &usage) {
  if (other.empty()) {
    send_all(fd, "[server] Usage: " + usage + "\n");
    return false;
  }
  if (other == me) {
    send_all(fd, "[server] You can't use that command on yourself.\n");
    return false;
  }
  if (!db_user_exists(other)) {
    send_all(fd, "[server] Invalid user: " + other + "\n");
    return false;
  }
  return true;
}

static void cmd_sendmessage(const std::string &me, int fd,
                            const std::string &args) {
  std::istringstream iss(args);
  std::string to, body;
  iss >> to;
  std::getline(iss, body);
  size_t start = body.find_first_not_of(" \t");
  body = (start == std::string::npos) ? "" : body.substr(start);

  std::lock_guard<std::mutex> lk(g_mu);
  if (!check_other_user_locked(me, fd, to, "sendmessage <user> <message>"))
    return;
  if (body.empty()) {
    send_all(fd, "[server] Usage: sendmessage <user> <message>\n");
    return;
  }

  sqlite3_int64 id = db_store(me, to, body); // always store first
  if (id < 0) {
    send_all(fd, "[server] Error: could not save message.\n");
    return;
  }
  if (deliver_if_online_locked(to, Msg{id, me, body, ""})) {
    send_all(fd, "[server] Delivered to " + to + ".\n");
    log_event(me + " -> " + to + " (delivered)");
  } else {
    send_all(fd, "[server] " + to +
                     " is offline. Saved; they'll get it on login.\n");
    log_event(me + " -> " + to + " (stored, recipient offline)");
  }
}

static void cmd_getmessages(const std::string &me, int fd,
                            const std::string &args) {
  std::istringstream iss(args);
  std::string other;
  iss >> other;

  std::lock_guard<std::mutex> lk(g_mu);
  if (!check_other_user_locked(me, fd, other, "getmessages <user>"))
    return;

  auto history = db_history(me, other);
  if (history.empty()) {
    send_all(fd, "[server] No messages with " + other + ".\n");
    return;
  }
  std::string out = "[server] Messages with " + other + ":\n";
  for (const auto &m : history)
    out += "  [" + m.sent_at + "] " + m.sender + ": " + m.body + "\n";
  send_all(fd, out);
}

static void cmd_deletemessages(const std::string &me, int fd,
                               const std::string &args) {
  std::istringstream iss(args);
  std::string other;
  iss >> other;

  std::lock_guard<std::mutex> lk(g_mu);
  if (!check_other_user_locked(me, fd, other, "deletemessages <user>"))
    return;

  int n = db_delete_conversation(me, other);
  if (n < 0) {
    send_all(fd, "[server] Error: could not delete messages.\n");
    return;
  }
  send_all(fd, "[server] Deleted " + std::to_string(n) + " message(s) with " +
                   other + ".\n");
  log_event(me + " deleted " + std::to_string(n) + " message(s) with " + other);
}

static void cmd_getuserlist(const std::string &me, int fd) {
  std::lock_guard<std::mutex> lk(g_mu);
  std::string out =
      "[server] Online users (" + std::to_string(g_online.size()) + "):\n";
  for (const auto &entry : g_online)
    out += "  " + entry.first + (entry.first == me ? " (you)\n" : "\n");
  send_all(fd, out);
}

static const char *HELP_TEXT = "[server] Commands:\n"
                               "  sendmessage <user> <message>\n"
                               "  getmessages <user>\n"
                               "  deletemessages <user>\n"
                               "  getuserlist\n"
                               "  shutdown\n";

// ------------------------------------------------------------- per-client code

// First line from the client is the username. Returns true if login succeeded.
// On failure the client gets an error and we close the connection, which
// makes the client exit.
static bool try_login(int fd, const std::string &ip, const std::string &name) {
  std::lock_guard<std::mutex> lk(g_mu);
  if (!db_user_exists(name)) {
    send_all(fd, "[server] Invalid username: " + name + "\n");
    log_event("Login rejected from " + ip + ": unknown user '" + name + "'");
    return false;
  }
  if (g_online.count(name)) {
    send_all(fd, "[server] " + name + " is already logged in.\n");
    log_event("Login rejected from " + ip + ": '" + name +
              "' already logged in");
    return false;
  }

  g_online[name] = fd;
  send_all(fd,
           "[server] Logged in as " + name + ". Type 'help' for commands.\n");
  log_event(name + " connected from " + ip + " (" +
            std::to_string(g_online.size()) + " online)");

  // Backlog: messages that arrived while offline, oldest first.
  auto pending = db_pending(name);
  if (!pending.empty()) {
    send_all(fd, "[server] " + std::to_string(pending.size()) +
                     " unread message(s):\n");
    for (const auto &m : pending)
      if (!deliver_if_online_locked(name, m))
        break;
  }
  return true;
}

static void handle_client(int fd, std::string ip) {
  // Bound how long a stuck client can block our sends (we send under g_mu).
  timeval tv{5, 0};
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

  std::string inbuf, line, user;
  if (recv_line(fd, inbuf, line) && try_login(fd, ip, line))
    user = line;

  // ---- command loop
  while (!user.empty() && recv_line(fd, inbuf, line)) {
    std::istringstream iss(line);
    std::string cmd, rest;
    iss >> cmd;
    std::getline(iss, rest);

    if (cmd == "sendmessage")
      cmd_sendmessage(user, fd, rest);
    else if (cmd == "getmessages")
      cmd_getmessages(user, fd, rest);
    else if (cmd == "deletemessages")
      cmd_deletemessages(user, fd, rest);
    else if (cmd == "getuserlist")
      cmd_getuserlist(user, fd);
    else if (cmd == "help")
      reply(fd, HELP_TEXT);
    else if (cmd == "shutdown")
      break;
    else if (!cmd.empty())
      reply(fd, "[server] Unknown command. Type 'help'.\n");
  }

  // ---- cleanup: remove from shared state BEFORE closing, under the lock,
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

// ------------------------------------------------------------------------ main

// We bind to INADDR_ANY (0.0.0.0) = every network interface, so there is no
// single "server address". List each interface's IPv4 address so clients know
// what to type in `connect`.
static void print_addresses() {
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

int main(int argc, char **argv) {
  int port = (argc > 1) ? std::atoi(argv[1]) : 8080;

  struct sigaction sa{};
  sa.sa_handler = on_signal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGINT, &sa, nullptr); // Ctrl+C
  sigaction(SIGTERM, &sa, nullptr);
  signal(SIGPIPE, SIG_IGN);

  db_init();

  int server_fd = socket(AF_INET, SOCK_STREAM, 0);
  if (server_fd < 0) {
    perror("socket");
    return 1;
  }
  int opt = 1;
  setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = INADDR_ANY;
  addr.sin_port = htons(static_cast<uint16_t>(port));
  if (bind(server_fd, (sockaddr *)&addr, sizeof(addr)) < 0) {
    perror("bind");
    return 1;
  }
  if (listen(server_fd, 10) < 0) {
    perror("listen");
    return 1;
  }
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
    {
      std::lock_guard<std::mutex> lk(g_mu);
      g_fds.insert(cfd);
      ++g_active;
    }
    std::thread(handle_client, cfd, std::string(ip)).detach();
  }

  // ---- graceful shutdown
  std::cout << "\nShutting down...\n";
  close(server_fd); // stop accepting
  {
    std::lock_guard<std::mutex> lk(g_mu);
    for (int fd : g_fds) {
      send_all(fd, "Server shutting down...\n");
      // Wakes the thread blocked in recv() (returns 0), so it cleans up.
      shutdown(fd, SHUT_RDWR);
    }
  }
  {
    std::unique_lock<std::mutex> lk(g_mu);
    g_cv.wait_for(lk, std::chrono::seconds(5), [] { return g_active == 0; });
  }
  sqlite3_close(g_db);
  std::cout << "Bye.\n";
}

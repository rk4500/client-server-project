// Chat server: thread-per-client, SQLite for message storage.
// Build: g++ -std=c++17 -pthread server.cpp -lsqlite3 -o server
#include "common.h"

#include <arpa/inet.h>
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

// ------------------------------------------------------------------- database
struct Msg {
  sqlite3_int64 id;
  std::string sender, body;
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
      "delivered);";
  char *err = nullptr;
  if (sqlite3_exec(g_db, schema, nullptr, nullptr, &err) != SQLITE_OK) {
    std::cerr << "Schema error: " << err << "\n";
    sqlite3_free(err);
    std::exit(1);
  }
}

static void db_add_user(const std::string &u) {
  Stmt q("INSERT OR IGNORE INTO users(username) VALUES(?)");
  q.bind(1, u);
  sqlite3_step(q.s);
}

static bool db_user_exists(const std::string &u) {
  Stmt q("SELECT 1 FROM users WHERE username=?");
  q.bind(1, u);
  return sqlite3_step(q.s) == SQLITE_ROW;
}

static sqlite3_int64 db_store(const std::string &from, const std::string &to,
                              const std::string &body) {
  Stmt q("INSERT INTO messages(sender, recipient, body) VALUES(?,?,?)");
  q.bind(1, from);
  q.bind(2, to);
  q.bind(3, body);
  sqlite3_step(q.s);
  return sqlite3_last_insert_rowid(g_db);
}

static void db_mark_delivered(sqlite3_int64 id) {
  Stmt q("UPDATE messages SET delivered=1 WHERE id=?");
  sqlite3_bind_int64(q.s, 1, id);
  sqlite3_step(q.s);
}

static std::vector<Msg> db_pending(const std::string &user) {
  std::vector<Msg> out;
  Stmt q("SELECT id, sender, body FROM messages "
         "WHERE recipient=? AND delivered=0 ORDER BY id");
  q.bind(1, user);
  while (sqlite3_step(q.s) == SQLITE_ROW) {
    out.push_back(
        {sqlite3_column_int64(q.s, 0),
         reinterpret_cast<const char *>(sqlite3_column_text(q.s, 1)),
         reinterpret_cast<const char *>(sqlite3_column_text(q.s, 2))});
  }
  return out;
}

static std::vector<std::string> db_all_users() {
  std::vector<std::string> out;
  Stmt q("SELECT username FROM users ORDER BY username");
  while (sqlite3_step(q.s) == SQLITE_ROW)
    out.push_back(reinterpret_cast<const char *>(sqlite3_column_text(q.s, 0)));
  return out;
}

// ------------------------------------------------------------ chat operations
// "_locked" functions require the caller to already hold g_mu.

// If `to` is online, push the message to them and mark it delivered.
static bool deliver_if_online_locked(const std::string &to, const Msg &m) {
  auto it = g_online.find(to);
  if (it == g_online.end())
    return false;
  if (!send_all(it->second, m.sender + ": " + m.body + "\n"))
    return false;
  db_mark_delivered(m.id);
  return true;
}

// Send a reply to our own client (takes the lock itself).
static void reply(int fd, const std::string &s) {
  std::lock_guard<std::mutex> lk(g_mu);
  send_all(fd, s);
}

static void cmd_send(const std::string &me, int fd, const std::string &args) {
  std::istringstream iss(args);
  std::string to, body;
  iss >> to;
  std::getline(iss, body);
  size_t start = body.find_first_not_of(' ');
  body = (start == std::string::npos) ? "" : body.substr(start);

  if (to.empty() || body.empty()) {
    reply(fd, "[server] Usage: send <user> <message>\n");
    return;
  }

  std::lock_guard<std::mutex> lk(g_mu);
  if (to == me) {
    send_all(fd, "[server] You can't message yourself.\n");
    return;
  }
  if (!db_user_exists(to)) {
    send_all(fd, "[server] No such user: " + to + "\n");
    return;
  }

  Msg m{db_store(me, to, body), me, body}; // always store first
  if (deliver_if_online_locked(to, m))
    send_all(fd, "[server] Delivered to " + to + ".\n");
  else
    send_all(fd, "[server] " + to +
                     " is offline. Saved; they'll get it on login.\n");
}

static void cmd_list(int fd) {
  std::lock_guard<std::mutex> lk(g_mu);
  std::string out = "[server] Users:\n";
  for (const auto &u : db_all_users())
    out += "  " + u + (g_online.count(u) ? " (online)\n" : " (offline)\n");
  send_all(fd, out);
}

static bool valid_name(const std::string &s) {
  if (s.empty() || s.size() > 20)
    return false;
  for (unsigned char c : s)
    if (!(isalnum(c) || c == '_'))
      return false;
  return true;
}

// ------------------------------------------------------------- per-client code
static void handle_client(int fd) {
  // Bound how long a stuck client can block our sends (we send under g_mu).
  timeval tv{5, 0};
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

  std::string inbuf, line, user;

  // ---- login: just a username, new names are auto-registered
  send_all(fd, "Welcome! Enter a username (letters, digits, _; max 20): ");
  while (user.empty()) {
    if (!recv_line(fd, inbuf, line))
      break;
    if (!valid_name(line)) {
      send_all(fd, "Invalid username. Try again: ");
      continue;
    }

    std::lock_guard<std::mutex> lk(g_mu);
    if (g_online.count(line)) {
      send_all(fd, "That user is already logged in. Try another: ");
      continue;
    }
    db_add_user(line);
    g_online[line] = fd;
    user = line;
    send_all(fd,
             "[server] Logged in as " + user + ". Type 'help' for commands.\n");

    // ---- backlog: undelivered messages, oldest first, as "sender: message"
    auto pending = db_pending(user);
    if (!pending.empty()) {
      send_all(fd, "[server] " + std::to_string(pending.size()) +
                       " message(s) received while you were offline:\n");
      for (const auto &m : pending)
        if (!deliver_if_online_locked(user, m))
          break;
    }
  }

  // ---- command loop
  while (!user.empty() && recv_line(fd, inbuf, line)) {
    std::istringstream iss(line);
    std::string cmd, rest;
    iss >> cmd;
    std::getline(iss, rest);

    if (cmd == "send")
      cmd_send(user, fd, rest);
    else if (cmd == "list")
      cmd_list(fd);
    else if (cmd == "help")
      reply(fd,
            "[server] Commands:\n  send <user> <message>\n  list\n  quit\n");
    else if (cmd == "quit")
      break;
    else if (!cmd.empty())
      reply(fd, "[server] Unknown command. Type 'help'.\n");
  }

  // ---- cleanup: remove from shared state BEFORE closing, under the lock,
  // so no other thread can send() to a closed (or reused) fd.
  {
    std::lock_guard<std::mutex> lk(g_mu);
    if (!user.empty())
      g_online.erase(user);
    g_fds.erase(fd);
    close(fd);
    --g_active;
  }
  g_cv.notify_all();
}

// ------------------------------------------------------------------------ main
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

  // poll() with a timeout lets us re-check g_stop twice a second,
  // instead of being stuck inside a blocking accept().
  while (!g_stop) {
    pollfd pfd{server_fd, POLLIN, 0};
    if (poll(&pfd, 1, 500) <= 0)
      continue;

    int cfd = accept(server_fd, nullptr, nullptr);
    if (cfd < 0)
      continue;
    {
      std::lock_guard<std::mutex> lk(g_mu);
      g_fds.insert(cfd);
      ++g_active;
    }
    std::thread(handle_client, cfd).detach();
  }

  // ---- graceful shutdown
  std::cout << "\nShutting down...\n";
  close(server_fd); // stop accepting
  {
    std::lock_guard<std::mutex> lk(g_mu);
    for (const auto &[name, fd] : g_online)
      send_all(fd, "[server] Server is shutting down. Goodbye!\n");
    // Wakes every thread blocked in recv() (returns 0), so they clean up.
    for (int fd : g_fds)
      shutdown(fd, SHUT_RDWR);
  }
  {
    std::unique_lock<std::mutex> lk(g_mu);
    g_cv.wait_for(lk, std::chrono::seconds(5), [] { return g_active == 0; });
  }
  sqlite3_close(g_db);
  std::cout << "Bye.\n";
}

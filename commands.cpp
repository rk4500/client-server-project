// Command handling: parses client commands and replies.
#include "commands.h"

#include "db.h"
#include "net.h"
#include "session.h"

#include <sys/socket.h>

#include <sstream>

// "_locked" functions require the caller to already hold g_mu.

// If `to` is online, push the message to them and mark it delivered.
static bool deliver_if_online_locked(const std::string &to, const Msg &m) {
  auto it = g_online.find(to);
  if (it == g_online.end())
    return false;
  if (!send_all(it->second,
                "Message from " + m.sender + ": " + m.body + "\n")) {
    // Send failed or timed out: treat the client as dead. shutdown() wakes
    // its thread (blocked in recv), which then removes it from g_online.
    // The message stays undelivered and is sent at the next login.
    shutdown(it->second, SHUT_RDWR);
    return false;
  }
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

  long long id = db_store(me, to, body); // always store first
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

bool try_login(int fd, const std::string &ip, const std::string &name) {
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

bool handle_command(const std::string &user, int fd, const std::string &line) {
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
    return false;
  else if (!cmd.empty())
    reply(fd, "[server] Unknown command. Type 'help'.\n");
  return true;
}

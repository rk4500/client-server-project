#pragma once
// Message storage (SQLite). Only db.cpp knows SQLite is used.
//
// NOT thread-safe on its own: every caller must hold g_mu (see session.h).
#include <string>
#include <vector>

struct Msg {
  long long id;
  std::string sender, body, sent_at;
};

// Open (or create) the database at `path` and load `valid_users` as the
// list of users allowed to log in. Returns false on failure.
bool db_open(const std::string &path,
             const std::vector<std::string> &valid_users);
void db_close();

bool db_user_exists(const std::string &user);

// Store a message. Returns its id, or -1 on failure.
long long db_store(const std::string &from, const std::string &to,
                   const std::string &body);
void db_mark_delivered(long long id);

// Messages sent to `user` that were never delivered, oldest first.
std::vector<Msg> db_pending(const std::string &user);

// Every message between `a` and `b` (both directions), oldest first.
std::vector<Msg> db_history(const std::string &a, const std::string &b);

// Delete every message between `a` and `b`. Returns the count, or -1 on error.
int db_delete_conversation(const std::string &a, const std::string &b);

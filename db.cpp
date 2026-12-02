// Database: all SQLite code lives here.
#include "db.h"

#include <sqlite3.h>

#include <iostream>

static sqlite3 *g_db = nullptr;

// RAII wrapper so prepared statements are always finalized, even on an
// early return. Constructor = prepare, destructor = finalize.
struct Stmt {
  sqlite3_stmt *s = nullptr;
  explicit Stmt(const char *sql) {
    if (sqlite3_prepare_v2(g_db, sql, -1, &s, nullptr) != SQLITE_OK)
      std::cerr << "SQL error: " << sqlite3_errmsg(g_db) << "\n";
  }
  ~Stmt() { sqlite3_finalize(s); }
  // Fill in the i-th '?' as plain data (never parsed as SQL).
  void bind(int i, const std::string &v) {
    sqlite3_bind_text(s, i, v.c_str(), -1, SQLITE_TRANSIENT);
  }
  std::string text(int col) {
    const unsigned char *t = sqlite3_column_text(s, col);
    return t ? reinterpret_cast<const char *>(t) : "";
  }
};

bool db_open(const std::string &path,
             const std::vector<std::string> &valid_users) {
  if (sqlite3_open(path.c_str(), &g_db) != SQLITE_OK) {
    std::cerr << "Cannot open database: " << sqlite3_errmsg(g_db) << "\n";
    return false;
  }
  // Fixed SQL with no user input, so sqlite3_exec() is fine here.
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
      // valid_users is the single source of truth: reload it every start.
      "DELETE FROM users;";
  char *err = nullptr;
  if (sqlite3_exec(g_db, schema, nullptr, nullptr, &err) != SQLITE_OK) {
    std::cerr << "Schema error: " << err << "\n";
    sqlite3_free(err);
    return false;
  }
  for (const auto &u : valid_users) {
    Stmt q("INSERT INTO users(username) VALUES(?)");
    q.bind(1, u);
    sqlite3_step(q.s);
  }
  return true;
}

void db_close() {
  sqlite3_close(g_db);
  g_db = nullptr;
}

bool db_user_exists(const std::string &user) {
  Stmt q("SELECT 1 FROM users WHERE username=?");
  q.bind(1, user);
  return sqlite3_step(q.s) == SQLITE_ROW;
}

long long db_store(const std::string &from, const std::string &to,
                   const std::string &body) {
  Stmt q("INSERT INTO messages(sender, recipient, body) VALUES(?,?,?)");
  q.bind(1, from);
  q.bind(2, to);
  q.bind(3, body);
  if (sqlite3_step(q.s) != SQLITE_DONE)
    return -1;
  return sqlite3_last_insert_rowid(g_db);
}

void db_mark_delivered(long long id) {
  Stmt q("UPDATE messages SET delivered=1 WHERE id=?");
  sqlite3_bind_int64(q.s, 1, id);
  sqlite3_step(q.s);
}

std::vector<Msg> db_pending(const std::string &user) {
  std::vector<Msg> out;
  Stmt q("SELECT id, sender, body FROM messages "
         "WHERE recipient=? AND delivered=0 ORDER BY id");
  q.bind(1, user);
  while (sqlite3_step(q.s) == SQLITE_ROW)
    out.push_back({sqlite3_column_int64(q.s, 0), q.text(1), q.text(2), ""});
  return out;
}

std::vector<Msg> db_history(const std::string &a, const std::string &b) {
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

int db_delete_conversation(const std::string &a, const std::string &b) {
  Stmt q("DELETE FROM messages "
         "WHERE (sender=?1 AND recipient=?2) OR (sender=?2 AND recipient=?1)");
  q.bind(1, a);
  q.bind(2, b);
  if (sqlite3_step(q.s) != SQLITE_DONE)
    return -1;
  return sqlite3_changes(g_db);
}

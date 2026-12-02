// Unit tests for the database layer (db.cpp).
// Uses an in-memory SQLite database (":memory:"), so no file is created and
// every run starts empty.
#include "../db.h"
#include "check.h"

static void test_users() {
  CHECK(db_user_exists("alice"));
  CHECK(db_user_exists("bob"));
  CHECK(!db_user_exists("mallory")); // not in the valid list
  CHECK(!db_user_exists(""));
  CHECK(!db_user_exists("Alice")); // usernames are case-sensitive
}

static void test_store_and_pending() {
  long long id1 = db_store("alice", "bob", "hello");
  long long id2 = db_store("alice", "bob", "second");
  CHECK(id1 > 0);
  CHECK(id2 > id1); // ids increase, so ORDER BY id = send order

  auto pending = db_pending("bob");
  CHECK(pending.size() == 2);
  CHECK(pending[0].sender == "alice" && pending[0].body == "hello");
  CHECK(pending[1].body == "second");
  CHECK(db_pending("alice").empty()); // alice was only the sender

  db_mark_delivered(id1);
  pending = db_pending("bob");
  CHECK(pending.size() == 1 && pending[0].id == id2);

  db_mark_delivered(id2);
  CHECK(db_pending("bob").empty());
}

static void test_history() {
  db_store("bob", "alice", "reply");
  db_store("alice", "carol", "not part of alice<->bob");

  auto h = db_history("alice", "bob");
  CHECK(h.size() == 3); // hello, second, reply (carol's excluded)
  CHECK(h[0].body == "hello");
  CHECK(h[2].sender == "bob" && h[2].body == "reply");
  CHECK(!h[0].sent_at.empty()); // timestamp filled in

  // Same conversation from the other side.
  CHECK(db_history("bob", "alice").size() == 3);
  CHECK(db_history("bob", "carol").empty());
}

static void test_delete() {
  CHECK(db_delete_conversation("bob", "alice") == 3);
  CHECK(db_history("alice", "bob").empty());
  CHECK(db_history("alice", "carol").size() == 1); // other chats untouched
  CHECK(db_delete_conversation("alice", "bob") == 0); // nothing left
}

// User text containing quotes or SQL must be stored as plain data.
static void test_sql_injection_is_harmless() {
  const std::string evil = "x'); DROP TABLE users; --";
  long long id = db_store("alice", "bob", evil);
  CHECK(id > 0);
  CHECK(db_user_exists("alice")); // users table still there
  auto h = db_history("alice", "bob");
  CHECK(h.size() == 1 && h[0].body == evil);

  CHECK(!db_user_exists("alice' OR '1'='1")); // no login bypass
  CHECK(db_store("alice", "bob", "don't break on apostrophes") > 0);
}

int main() {
  if (!db_open(":memory:", {"alice", "bob", "carol"})) {
    std::cerr << "could not open test database\n";
    return 1;
  }
  test_users();
  test_store_and_pending();
  test_history();
  test_delete();
  test_sql_injection_is_harmless();
  db_close();
  return report("test_db");
}

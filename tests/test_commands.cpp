// Unit tests for login and command handling (commands.cpp).
//
// No real server or network: socketpair() gives two connected sockets inside
// this process. The server code writes to one end, the test reads the other.
#include "../commands.h"
#include "../db.h"
#include "../session.h"
#include "check.h"

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <string>

// One fake client connection: `server_fd` is what the server code sees,
// `client_fd` is what the "user" would read.
struct FakeClient {
  int server_fd = -1, client_fd = -1;
  FakeClient() {
    int fds[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, fds);
    server_fd = fds[0];
    client_fd = fds[1];
  }
  ~FakeClient() {
    close(server_fd);
    if (client_fd >= 0)
      close(client_fd);
  }
  // Everything the server has sent so far (waits briefly for data).
  std::string read() {
    std::string out;
    pollfd p{client_fd, POLLIN, 0};
    while (poll(&p, 1, 100) > 0) {
      char buf[4096];
      ssize_t n = recv(client_fd, buf, sizeof(buf), 0);
      if (n <= 0)
        break;
      out.append(buf, static_cast<size_t>(n));
    }
    return out;
  }
};

static bool contains(const std::string &s, const std::string &part) {
  return s.find(part) != std::string::npos;
}

int main() {
  if (!db_open(":memory:", {"alice", "bob", "carol"})) {
    std::cerr << "could not open test database\n";
    return 1;
  }
  FakeClient alice, bob, alice2, mallory;

  // ---- login
  CHECK(!try_login(mallory.server_fd, "test", "mallory"));
  CHECK(contains(mallory.read(), "Invalid username: mallory"));

  CHECK(try_login(alice.server_fd, "test", "alice"));
  CHECK(contains(alice.read(), "Logged in as alice"));
  CHECK(g_online.count("alice") == 1);

  CHECK(!try_login(alice2.server_fd, "test", "alice")); // duplicate session
  CHECK(contains(alice2.read(), "already logged in"));

  // ---- offline message, delivered at login
  handle_command("alice", alice.server_fd, "sendmessage bob hello bob");
  CHECK(contains(alice.read(), "bob is offline. Saved"));

  CHECK(try_login(bob.server_fd, "test", "bob"));
  std::string r = bob.read();
  CHECK(contains(r, "1 unread message(s)"));
  CHECK(contains(r, "Message from alice: hello bob"));

  // ---- real-time message
  handle_command("alice", alice.server_fd, "sendmessage bob   hi there  ");
  CHECK(contains(alice.read(), "Delivered to bob"));
  CHECK(contains(bob.read(), "Message from alice: hi there"));

  // ---- sendmessage errors
  handle_command("alice", alice.server_fd, "sendmessage zed hi");
  CHECK(contains(alice.read(), "Invalid user: zed"));
  handle_command("alice", alice.server_fd, "sendmessage alice hi");
  CHECK(contains(alice.read(), "yourself"));
  handle_command("alice", alice.server_fd, "sendmessage bob");
  CHECK(contains(alice.read(), "Usage: sendmessage"));
  handle_command("alice", alice.server_fd, "sendmessage");
  CHECK(contains(alice.read(), "Usage: sendmessage"));

  // ---- getuserlist: only online users
  handle_command("alice", alice.server_fd, "getuserlist");
  r = alice.read();
  CHECK(contains(r, "Online users (2)"));
  CHECK(contains(r, "alice (you)"));
  CHECK(contains(r, "bob"));
  CHECK(!contains(r, "carol")); // valid but offline

  // ---- getmessages
  handle_command("bob", bob.server_fd, "getmessages alice");
  r = bob.read();
  CHECK(contains(r, "Messages with alice"));
  CHECK(r.find("hello bob") < r.find("hi there")); // oldest first
  handle_command("bob", bob.server_fd, "getmessages zed");
  CHECK(contains(bob.read(), "Invalid user: zed"));
  handle_command("bob", bob.server_fd, "getmessages carol");
  CHECK(contains(bob.read(), "No messages with carol"));

  // ---- deletemessages
  handle_command("bob", bob.server_fd, "deletemessages alice");
  CHECK(contains(bob.read(), "Deleted 2 message(s) with alice"));
  handle_command("alice", alice.server_fd, "getmessages bob");
  CHECK(contains(alice.read(), "No messages with bob")); // gone for both
  handle_command("bob", bob.server_fd, "deletemessages zed");
  CHECK(contains(bob.read(), "Invalid user: zed"));

  // ---- other commands
  handle_command("alice", alice.server_fd, "help");
  CHECK(contains(alice.read(), "deletemessages <user>"));
  handle_command("alice", alice.server_fd, "dance");
  CHECK(contains(alice.read(), "Unknown command"));
  CHECK(handle_command("alice", alice.server_fd, "") == true); // ignored
  CHECK(handle_command("alice", alice.server_fd, "shutdown") == false);

  // ---- dead client: send fails, message is kept for the next login
  close(bob.client_fd); // bob's side vanishes
  bob.client_fd = -1;
  handle_command("alice", alice.server_fd, "sendmessage bob are you there");
  CHECK(contains(alice.read(), "bob is offline. Saved"));
  auto pending = db_pending("bob");
  CHECK(pending.size() == 1 && pending[0].body == "are you there");

  db_close();
  return report("test_commands");
}

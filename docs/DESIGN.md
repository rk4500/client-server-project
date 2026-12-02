# Design Document: Multi-User Client-Server Messaging Application

**Course:** CSIT203, Operating Systems  
**Group members:** _(fill in)_

---

## 1. Overview

This project is a multi-user chat system built on the client-server model, written in C++17 for Linux (it also builds on macOS).

- The **server** is one process. It accepts TCP connections from many clients at once, keeps track of who is online, routes messages between users, and stores every message in an SQLite database.
- The **client** is a separate process with a command-line interface. It connects to the server, sends the user's commands, and prints incoming messages in real time.

Clients never talk to each other directly and never store anything locally. All messages go through the server, and only the server keeps history.

### 1.1 Building and running

```
make                      # builds build/server and build/client
./build/server [port]     # default port 8080; Ctrl+C to shut down
./build/client [port]     # then type: connect <server IP> <username>
make test                 # unit, component and system tests
```

The server needs the SQLite development package (`libsqlite3-dev` on Ubuntu). On macOS it is part of the Xcode Command Line Tools.

### 1.2 Commands

| Command | What it does |
|---|---|
| `connect <server IP> <username>` | Connect and log in (client side) |
| `sendmessage <user> <message>` | Send a message, live if the user is online, stored otherwise |
| `getmessages <user>` | Show the full conversation with `<user>`, oldest first, with timestamps |
| `deletemessages <user>` | Delete every message between you and `<user>` from the database |
| `getuserlist` | List the users who are currently online |
| `shutdown` | Disconnect from the server and exit the client |
| `help` | List the commands |

Incoming messages are displayed as `Message from <sender>: <text>`. The valid users are listed in `VALID_USERS` in `server.cpp`.

---

## 2. System architecture

![System architecture](diagrams/architecture.svg)

The system has three layers:

1. **Client processes.** One per user. Each holds a single TCP connection to the server and, once connected, runs two threads: a main thread that reads keyboard input and sends commands, and a receiver thread that reads from the socket and prints incoming messages (Section 5).
2. **Server threads.** The main thread only accepts connections. Every accepted connection gets its own thread, which reads that client's commands and carries them out.
3. **Shared state and storage.** The list of online users, the set of open sockets, the thread counter and the database connection are shared by all client threads and protected by one mutex, `g_mu`.

### 2.1 Data flow of a message

1. krish types `sendmessage bob hi`. The client's main thread sends that line over TCP.
2. On the server, krish's thread reads the line with `recv_line` and calls `handle_command`.
3. The thread locks `g_mu`, checks that `bob` is a valid user, and **stores the message first** (`delivered = 0`).
4. If bob is online, the same thread writes `Message from krish: hi` directly to bob's socket and marks the row delivered. bob's client prints it from its receiver thread.
5. If bob is offline, the row stays `delivered = 0` and is sent the next time bob logs in.

Section 6 shows this as a sequence diagram.

### 2.2 Source code organisation

The code is split by responsibility, as the specification asks: networking, threading, database, and command handling.

| File | Responsibility |
|---|---|
| `net.h` / `net.cpp` | **Networking**: `send_all`, `recv_line` (message framing), `connect_to` (client), `listen_on` and `print_addresses` (server) |
| `session.h` / `session.cpp` | **Threading**: shared state, the per-client thread (`handle_client`), shutdown coordination |
| `db.h` / `db.cpp` | **Database**: all SQLite code; no other file knows SQLite is used |
| `commands.h` / `commands.cpp` | **Command handling**: login and every chat command |
| `server.cpp` | Server entry point: signal setup, accept loop, list of valid users |
| `client.cpp` | Client entry point: `connect` command, input thread, receiver thread |
| `tests/` | Unit, component and system tests |

Each `.cpp` is compiled separately into an object file in `build/`, and the object files are linked into the two programs. `net.o` is shared by both programs; only the server links SQLite.

![Build structure](diagrams/build.svg)

---

## 3. Communication protocol

### 3.1 Transport and framing

Communication uses **TCP sockets** (IPv4). TCP is a byte stream with no message boundaries: one `recv()` can return half a message or two messages joined together. The protocol therefore frames every message as **one line of text ending in `\n`**.

- `send_all()` loops until the whole line is written, because `send()` may write only part of it.
- `recv_line()` keeps a per-connection buffer and returns exactly one line at a time, keeping any extra bytes for the next call. Lines longer than 4096 bytes close the connection, so a misbehaving client can't make the server buffer unlimited data.
- A message can't contain a newline, because the client reads input with `getline`. So a line always means exactly one message, and parsing is unambiguous.

### 3.2 Client → server

| Line | Meaning |
|---|---|
| `<username>` | **Always the first line.** Login request |
| `sendmessage <user> <text>` | Text is everything after the user name (leading spaces trimmed) |
| `getmessages <user>` | |
| `deletemessages <user>` | |
| `getuserlist` | |
| `help` | |
| `shutdown` | Server ends this session and closes the socket |

The first word of a line is the command, and the second word (if any) is the target user. Unknown commands get an error reply and the session continues.

### 3.3 Server → client

| Line | Meaning |
|---|---|
| `Message from <sender>: <text>` | A chat message (live or unread) |
| `[server] ...` | Reply to a command: confirmation, list, history, or error |
| `Server shutting down...` | Broadcast before the server exits |
| *(connection closed)* | Login rejected, session ended, or server shut down |

The client doesn't parse server replies; it prints them. The only event the client has to act on is the connection closing. That one signal covers all three cases (rejected login, server shutdown, server crash) with the same handling: print `[disconnected from server]` and exit.

---

## 4. Server design

### 4.1 Threads

| Thread | Count | Job |
|---|---|---|
| Main thread | 1 | Set up signals, DB and listening socket. Loop on `poll()` + `accept()`. Run the shutdown sequence |
| Client thread | 1 per connection | Login, then read and execute commands until the client leaves. Clean up its own entry |

Client threads are created with `std::thread(...).detach()`. Instead of joining them, the server counts running threads in `g_active` and waits for the count to reach zero at shutdown, using a condition variable (Section 7.4).

### 4.2 Life of a client thread

![Client thread lifecycle](diagrams/client_thread_lifecycle.svg)

1. **Start** (`start_client_thread`): under `g_mu`, add the socket to `g_fds` and increment `g_active` *before* the thread starts. Shutdown can then never miss a thread that is just starting.
2. **Login** (`try_login`): the first line is the username. It is rejected if it is not in the `users` table or already in `g_online`. The client is told why and the connection is closed. Otherwise the user is added to `g_online`, gets a welcome, and gets all unread messages.
3. **Command loop**: `recv_line` → `handle_command`, until the client sends `shutdown`, disconnects, or the server calls `shutdown()` on the socket.
4. **Cleanup**: under `g_mu`, remove the user from `g_online` and the socket from `g_fds`, then `close()` it and decrement `g_active`. Finally `notify_all()` on the condition variable. Removing the entry *before* closing, under the lock, guarantees no other thread can send to a closed, or reused, socket number.

### 4.3 Data structures

| Name | Type | Contents | Protected by |
|---|---|---|---|
| `g_online` | `std::map<std::string, int>` | username → socket of every logged-in user | `g_mu` |
| `g_fds` | `std::set<int>` | every open client socket, logged in or not (needed for the shutdown broadcast) | `g_mu` |
| `g_active` | `int` | number of running client threads | `g_mu` |
| `g_cv` | `std::condition_variable` | signalled whenever a client thread finishes | used with `g_mu` |
| `g_stop` | `volatile sig_atomic_t` | set to 1 by the signal handler | written only by the handler |
| `g_db` | `sqlite3*` | the single database connection (private to `db.cpp`) | `g_mu` |

A `std::map` is used for the online list because lookups by name are fast (O(log n)) and the map is kept sorted, so `getuserlist` prints users alphabetically for free.

### 4.4 Message queues

Each user's queue of unread messages is stored in the database, not in memory. It is the set of rows with `recipient = user AND delivered = 0`. This means:

- Unread messages survive a server restart.
- There is one source of truth: no in-memory queue can disagree with the database.
- An index on `(recipient, delivered)` keeps the login-time lookup fast.

A message is **always stored before delivery is attempted**. If delivery fails, nothing is lost: the row simply stays undelivered.

### 4.5 Command handling

| Function | Checks | Action |
|---|---|---|
| `cmd_sendmessage` | target given, not yourself, valid user, non-empty text | `db_store`, then deliver if online |
| `cmd_getmessages` | target given, not yourself, valid user | `db_history`: both directions, oldest first, local time |
| `cmd_deletemessages` | target given, not yourself, valid user | `db_delete_conversation`: reports how many rows were deleted |
| `cmd_getuserlist` | none | lists `g_online`, marks the caller with `(you)` |

The three commands that take a user share one check function, `check_other_user_locked`, so their error messages are consistent: `Usage: ...`, `You can't use that command on yourself.`, `Invalid user: <name>`.

### 4.6 Server console

The server prints its addresses at startup (it listens on all interfaces, so there is no single address), then logs events as they happen:

```
Chat server listening on port 8080 (Ctrl+C to stop)
Clients can connect to:
  127.0.0.1  (lo)
  172.16.162.224  (wlo1)
[log] krish connected from 172.16.162.30 (1 online)
[log] krish -> bob (stored, recipient offline)
[log] Login rejected from 172.16.162.31: 'krish' already logged in
[log] bob connected from 172.16.162.31 (2 online)
[log] bob deleted 1 message(s) with krish
```

---

## 5. Client design

![Client threads](diagrams/client_threads.svg)

The client has two phases.

**Phase 1: connect (main thread only).** The client reads lines until it gets `connect <server IP> <username>`. `connect_to()` resolves the address with `getaddrinfo()`, so both IPs and names like `localhost` work, and opens the TCP connection. The username is sent as the first line. A failed connection prints the error and lets the user try again.

**Phase 2: two threads.** A client has to wait for two things at once: the keyboard and the network. A single thread blocked in `getline()` could not print a message that arrives meanwhile, so the client uses two threads:

| Thread | Loop | Ends when |
|---|---|---|
| Main | `getline(cin)` → `send_all(sock)` | user types `shutdown` or closes stdin (Ctrl+D) |
| Receiver | `recv(sock)` → print to screen | server closes the connection |

The two threads share only the socket (one only writes, the other only reads, which is safe) and one flag, `g_quitting` (`std::atomic<bool>`). The main thread sets it before a deliberate exit. When the receiver sees the connection close, it checks the flag:

- **Set:** the user typed `shutdown`. The receiver stays quiet and the main thread prints `Disconnected. Bye.`
- **Not set:** the server went away (rejected login, server shutdown, crash). The receiver prints `[disconnected from server]` and ends the process with `std::_Exit(0)`. The main thread is stuck in `getline()` waiting for the keyboard and can't be woken, so the receiver ends the process directly. Output is flushed first.

The client ignores `SIGPIPE`, so writing to a socket the server has closed gives an error instead of killing the process.

---

## 6. Interaction sequences

### 6.1 Login

![Login sequence](diagrams/seq_login.svg)

### 6.2 Sending a message

![sendmessage sequence](diagrams/seq_sendmessage.svg)

The sender's thread writes directly to the recipient's socket. The recipient's own server thread isn't involved, because it is busy waiting for the recipient's commands. This is safe because every socket write happens while holding `g_mu` (Section 7.2).

### 6.3 Server shutdown

![Shutdown sequence](diagrams/seq_shutdown.svg)

---

## 7. Concurrency design

![Synchronisation primitives](diagrams/concurrency.svg)

### 7.1 Shared data and its protection

| Shared resource | Accessed by | Protection |
|---|---|---|
| `g_online`, `g_fds`, `g_active` | all client threads, main thread | `g_mu` |
| SQLite connection | all client threads, main thread (open/close) | `g_mu` |
| Writes to any client socket | all client threads, main thread (broadcast) | `g_mu` |
| `std::cout` (server log) | all threads | `g_log_mu` |
| `g_stop` | signal handler writes, main thread reads | `volatile sig_atomic_t` |
| `g_quitting` (client) | client main thread writes, receiver reads | `std::atomic<bool>` |

What is **not** shared needs no lock. Each client thread's input buffer (`inbuf`), its `user` string, and the reading side of its socket belong to that thread alone. Most of the time a thread is blocked in `recv()` **without holding any lock**, so idle clients cost nothing.

### 7.2 One global mutex

The server uses a single mutex, `g_mu`, for all shared state, the database and every socket write. Every lock is taken with `std::lock_guard` (or `std::unique_lock` for the condition variable), so it is released automatically when the scope ends, including on early `return`s.

**Why one lock:**

- **Deadlock can't happen** with one lock: there is no second lock to acquire in the wrong order. `g_log_mu` is the only other mutex, it is always taken *after* `g_mu` (never the reverse), and nothing is locked while holding it.
- **Compound operations stay atomic.** "Check bob is online, store the message, send it, mark it delivered" happens as one unit, so bob can't log out halfway through.
- **No use-after-close.** Sends happen under the same lock that cleanup holds while it removes a socket and closes it. A sender can never write to a socket number that has been closed, or closed and reused by a new client.
- **SQLite is used safely.** One connection is used by one thread at a time.

**Cost:** clients take turns. Each critical section is short (a map lookup, a small DB query, a send that normally just copies into the kernel buffer), so this is unnoticeable at the scale of this project.

**Naming convention:** functions ending in `_locked` (e.g. `deliver_if_online_locked`, `check_other_user_locked`) must be called with `g_mu` already held. Functions without the suffix take the lock themselves.

### 7.3 Slow or stuck clients

Because sends happen under `g_mu`, a client that stops reading could block a send and with it every other client. Two measures bound this:

1. Every client socket has a **5-second send timeout** (`SO_SNDTIMEO`). In practice a send only blocks once the kernel's socket buffer (hundreds of KB) is full, which in testing took about 2 MB of unread messages.
2. If a send fails or times out, the server **treats the client as dead**: it calls `shutdown()` on that socket, which wakes the client's thread to run its normal cleanup. The message stays undelivered in the database and arrives at the next login. So a stuck client stalls the server at most once (5 s), not once per message.

A design with one send mutex per client would remove even that single stall, at the cost of more locks and lock-ordering rules. We chose the simpler design.

### 7.4 Waiting for threads at shutdown

Client threads are detached, so the main thread can't `join()` them. Instead:

- `g_active` counts running client threads (incremented before each thread starts, decremented in its cleanup, both under `g_mu`).
- Each thread calls `g_cv.notify_all()` after its cleanup.
- At shutdown the main thread calls `g_cv.wait_for(lock, 5 s, [] { return g_active == 0; })`. This releases `g_mu` while it sleeps, so client threads can take the lock to clean up, and it rechecks the condition on every wake-up, which also handles spurious wake-ups. The 5-second limit guarantees the server exits even if a thread is stuck.

### 7.5 Signals

`SIGINT` (Ctrl+C) and `SIGTERM` are handled with `sigaction`. The handler only sets `g_stop = 1`. Signal handlers can interrupt a thread at any instruction, even while it holds a lock or is inside `malloc`, so they may only do async-signal-safe work, and writing a `volatile sig_atomic_t` is the standard safe operation. All real shutdown work happens in the main thread after it notices the flag.

The main thread waits for connections with `poll()` and a 500 ms timeout instead of blocking in `accept()`. So whichever thread the OS delivers the signal to, the main thread sees `g_stop` within half a second.

`SIGPIPE` is ignored in both programs, and sends also use `MSG_NOSIGNAL` on Linux. Writing to a socket whose other end has closed returns an error instead of killing the process.

### 7.6 Shutdown handling

**Server shutdown (Ctrl+C):**

1. The signal handler sets `g_stop`, and the accept loop ends.
2. The listening socket is closed, so no new clients can connect.
3. Under `g_mu`, every open socket (logged in or still at login) is sent `Server shutting down...` and then `shutdown(fd, SHUT_RDWR)`. That makes every client thread's blocked `recv()` return 0, and makes every client print the message and exit.
4. The main thread waits on `g_cv` until all client threads have cleaned up (at most 5 s).
5. The database is closed and the server prints `Bye.`

**Client shutdown:** the `shutdown` command sends `shutdown` to the server and closes the socket; Ctrl+D (end of input) just closes the socket. Either way the server's thread for that client leaves its loop and removes the user from the online list. If the client is killed (e.g. Ctrl+C), the OS closes the socket, the server's `recv()` returns 0, and the same cleanup runs.

---

## 8. Database design

![Data model](diagrams/data_model.svg)

SQLite stores everything in one file, `chat.db`, created in the directory where the server starts.

- **`users`** holds the valid usernames. It is cleared and reloaded from `VALID_USERS` in `server.cpp` every time the server starts, so the code is the single source of truth for who may log in.
- **`messages`** holds every message ever sent. `sent_at` is filled in by SQLite. `delivered` is the per-user message queue (Section 4.4). `id` is auto-incrementing, so `ORDER BY id` is the order in which messages were sent.
- **History** (`getmessages`) selects rows where `(sender = me AND recipient = them) OR (sender = them AND recipient = me)`. **Delete** (`deletemessages`) removes the same set. Deleting removes the conversation for both users, because there is a single shared copy on the server.

### 8.1 Safe queries

The database layer uses SQLite's C API directly, in two ways:

- **`sqlite3_exec()`** only for fixed SQL with no user input: the schema at startup.
- **Prepared statements** (`sqlite3_prepare_v2` → `sqlite3_bind_text` → `sqlite3_step` → `sqlite3_finalize`) for every query that involves a username or message text. The SQL has `?` placeholders, and values are bound separately as data. User text is never parsed as SQL, so input like `x'); DROP TABLE users; --` is stored as an ordinary message, and apostrophes in normal text (`don't`) work. There is a test for both.

Prepared statements are wrapped in a small **RAII** class, `Stmt`. The constructor prepares and the destructor finalizes. The destructor runs when the object goes out of scope, so every statement is finalized on every path through the function, including early returns, and none can leak.

### 8.2 Error handling

`db_store` and `db_delete_conversation` check `sqlite3_step()`'s result and report failure (`-1`). The command layer then tells the user (`Error: could not save message.`) instead of claiming success. `db_open` failures stop the server at startup with a message.

---

## 9. OS concepts used

| Concept | Where in this project |
|---|---|
| **Process management** | Server and every client are separate processes. Each client is started independently and can run on a different machine |
| **Concurrency & threading** | Server: one thread per client (`std::thread`) plus the main accept thread. Client: separate input and receiver threads |
| **Synchronisation** | `std::mutex` (`g_mu`, `g_log_mu`) with RAII `lock_guard`; `std::condition_variable` to wait for threads at shutdown; `std::atomic<bool>` in the client; lock-ordering rule; `_locked` naming convention |
| **IPC** | TCP sockets: `socket`, `bind`, `listen`, `accept`, `connect`, `send`, `recv`, `shutdown`. Line-based protocol with explicit framing. Tests use `socketpair()` |
| **I/O management** | `poll()` with a timeout multiplexes "new connection" and "time to stop" in the accept loop; socket send timeout (`SO_SNDTIMEO`); `getaddrinfo` for name resolution; `getifaddrs` to list interfaces |
| **File system & persistence** | SQLite database file `chat.db`: messages and the unread queue survive restarts |
| **Signal handling** | `sigaction` for `SIGINT` / `SIGTERM` with an async-signal-safe handler; `SIGPIPE` ignored; shutdown broadcast to every client |

---

## 10. Error handling and edge cases

| Situation | Behaviour |
|---|---|
| Unknown username at login | `Invalid username: <name>`, connection closed, client exits |
| User already logged in | `<name> is already logged in.`, connection closed, client exits |
| Command targets an unknown user | `Invalid user: <name>`, session continues |
| Command targets yourself | `You can't use that command on yourself.` |
| Missing arguments | `Usage: ...` for that command |
| Unknown command | `Unknown command. Type 'help'.` |
| Recipient offline | Message stored; sender told; delivered at the recipient's next login |
| Recipient's connection dead or stuck | Send fails or times out (5 s); recipient disconnected; message kept for next login |
| Client killed / network drops | `recv()` returns 0 or an error; the thread cleans up; user goes offline |
| Line over 4096 bytes | Connection closed (protects server memory) |
| Message containing quotes or SQL | Stored as plain text (prepared statements) |
| Server shuts down | Every client gets `Server shutting down...` and exits |
| Server unreachable | Client prints the `connect` error and lets the user retry |

---

## 11. Testing strategy

![Test layers](diagrams/tests.svg)

Tests are layered from small to large scope. Each layer catches a different kind of bug. `make test` builds and runs all three (86 checks, about 10 seconds).

### 11.1 Unit tests: `tests/test_db.cpp` (28 checks)

Tests `db.cpp` on its own against an **in-memory** SQLite database (`":memory:"`), so every run starts clean and leaves no file.

| Area | Cases |
|---|---|
| Users | valid users exist; unknown, empty and wrong-case names don't |
| Store / pending | ids increase; pending holds only undelivered messages for that recipient; marking delivered removes them from pending |
| History | both directions, oldest first, timestamps present; other conversations excluded |
| Delete | removes only that conversation; returns the count; deleting again returns 0 |
| Injection | `x'); DROP TABLE users; --` stored verbatim and the table survives; `alice' OR '1'='1` is not a valid user; apostrophes work |

### 11.2 Component tests: `tests/test_commands.cpp` (34 checks)

Tests login and every command through the real `commands.cpp`, `session.cpp`, `db.cpp` and `net.cpp`, without a server or network. `socketpair()` creates two connected sockets in one process. The code under test writes to one end, and the test reads what a client would see from the other.

Cases include: unknown user and duplicate login rejected; message to an offline user stored and then delivered with an unread count at login; live delivery; every error message (invalid user, yourself, missing text, missing user); `getuserlist` lists only online users; `getmessages` order and errors; `deletemessages` removes history for both users; `help`; unknown and empty commands; `shutdown` ends the session; and a **dead client** (its socket end closed): the send fails, the sender is told the user is offline, and the message stays pending.

### 11.3 System test: `tests/system_test.sh` (24 checks)

Runs the real `build/server` (in a temporary directory with a fresh database) and 7 real `build/client` processes over TCP, with scripted input:

- 5 users online at once (`getuserlist` shows 5), with a 6th joining later
- live delivery; `getmessages` and `deletemessages` end to end
- **concurrency:** three clients each send 20 messages to the same user at the same moment, and all 60 must arrive
- offline message delivered to a user who logs in later, with the unread count
- unknown-user and duplicate-session logins rejected, and the rejected client exits
- `SIGINT` to the server (same as Ctrl+C): every client receives `Server shutting down...` and the server exits cleanly

### 11.4 Stress test of a stuck client (manual)

During development a client was made to stop reading while another flooded it with 3 KB messages. The first 717 messages fit in kernel buffers. The next send timed out after 5 s, and the stuck client was disconnected once. Every later message was immediately reported as stored, and on re-login the client received all 1376 undelivered messages, starting with the one that was interrupted. This confirmed the behaviour in Section 7.3.

---

## 12. Limitations and possible improvements

- **One global lock.** Simple and provably safe, but clients take turns; one per-client send lock would remove the single 5-second stall a stuck client can cause.
- **"Delivered" means handed to the operating system.** If the recipient's client crashes before printing, the message counts as delivered (it is still in `getmessages`). Application-level acknowledgements would fix this.
- **No passwords.** Login checks the username against a fixed list, as the specification requires; there is no password or encryption.
- **IPv4 only**, and the user list is changed by editing `VALID_USERS` and restarting.
- **Shutdown timeout.** If a client thread is still stuck after 5 seconds, the server exits anyway, closing the database while that thread may still exist. The operating system cleans up the process; this only affects an already-broken connection.

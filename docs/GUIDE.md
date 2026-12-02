# The Group Guide: how our chat app actually works

This is the casual, from-scratch explanation for us. `DESIGN.md` is the formal document we submit. This one is for understanding everything well enough to explain it, defend it, and change it live in the demo.

Read it top to bottom once. After that, use the Q&A (section 8) and the "change it live" recipes (section 7) as a cheat sheet.

---

## 0. Run it in 60 seconds

```bash
make                    # compiles everything into build/
./build/server          # terminal 1: the server (Ctrl+C to stop)
./build/client          # terminal 2, 3, 4...: one per user
connect localhost krish # type this inside each client (use a different user each time)
```

Valid users are in `server.cpp`: `krish, bob, carol, dave, eve, frank`. Inside a client, type `help` to see the commands.

**On different laptops:** the server prints its addresses when it starts. Use the Wi-Fi one (not `127.0.0.1`) on the other laptops: `connect 172.16.x.x bob`. If it can't connect, it's almost always a firewall or a network that blocks device-to-device traffic (college Wi-Fi often does). A phone hotspot usually works.

`make test` runs all our tests (86 checks, about 10 seconds).

---

## 1. The big picture

Think of the server as a **post office with a receptionist and a desk clerk for each customer**:

- The **receptionist** (main thread) only greets people at the door (`accept()`) and assigns each one a clerk.
- Each **clerk** (client thread) serves exactly one customer: reads their requests and carries them out.
- There's **one shared logbook** (the online list and the database) that every clerk needs. Only one clerk may write in it at a time, so there's **one key** to the logbook (the mutex `g_mu`).
- The **filing cabinet** (SQLite `chat.db`) keeps every letter ever sent, including ones not yet picked up.

When krish sends bob a message, krish's clerk takes the key, files the letter, and if bob is in the building, hands it to bob directly. Then it gives the key back.

![architecture](diagrams/architecture.svg)

---

## 2. The basics you need

### 2.1 Processes vs threads

- A **process** is a running program with its own memory. The server is one process; each client is another. They can't see each other's variables at all, so they talk over the network.
- A **thread** is a line of execution *inside* a process. Threads in the same process share memory: every server thread can see `g_online`. That sharing is convenient, and it's also why we need locks.

### 2.2 Sockets, IPs, ports, TCP

- A **socket** is the OS's handle for a network connection. In code it's just an `int` (a file descriptor, "fd"). You `send()` bytes into it and `recv()` bytes out of it.
- An **IP address** finds the machine. A **port** finds the program on that machine. Our server uses port 8080 by default.
- `127.0.0.1` (`localhost`) means "this same machine". `0.0.0.0` (`INADDR_ANY`) is what the server *listens* on, meaning "every network card I have". That's why it prints several addresses at startup.
- **TCP** is like a phone call: you connect first, then bytes arrive reliably and in order. It does **not** keep message boundaries. If you send "hi\n" and "yo\n", the other side might get "hi\nyo\n" in one `recv()`, or "h" then "i\nyo\n". So we need **framing**.

**Our framing:** every message is one line ending in `\n`. `recv_line()` in `net.cpp` keeps a buffer, reads until it sees `\n`, returns exactly one line, and keeps the leftover bytes for next time. `send_all()` loops because `send()` might send only part of the data.

Server side: `socket()` → `bind()` (claim the port) → `listen()` → `accept()` (one new socket per client).  
Client side: `socket()` → `connect()`.  
Those are in `listen_on()` and `connect_to()` in `net.cpp`.

### 2.3 Blocking

`recv()`, `accept()` and `getline()` **block**: the thread sleeps until something happens. That's why we need threads. A thread stuck in `recv()` for krish can't also serve bob, so bob gets his own thread.

### 2.4 Why the client has two threads

The client must wait for **two things at once**: you typing, and messages arriving. If one thread sat in `getline()` waiting for the keyboard, an incoming message would just sit there until you pressed Enter. So:

- **Main thread:** keyboard → socket
- **Receiver thread:** socket → screen

![client](diagrams/client_threads.svg)

### 2.5 Race conditions and mutexes

A **race condition** is when two threads touch the same data at the same time and the result depends on luck. Example without a lock:

1. krish's thread checks: "is bob online?" → yes, fd 7
2. *(meanwhile)* bob's thread: bob quits → removes him, `close(7)`
3. *(meanwhile)* a new user connects and the OS **reuses fd 7** for them
4. krish's thread sends bob's message to fd 7 → **the wrong person gets it**

A **mutex** (mutual exclusion) is a lock that only one thread can hold at a time. Others trying to lock it wait. We wrap every use of shared stuff in:

```cpp
std::lock_guard<std::mutex> lk(g_mu);   // locks here
...                                      // only one thread can be in here
                                         // unlocks automatically at the closing }
```

With the lock, steps 1 and 4 happen together while bob's cleanup (step 2) waits, so the race is impossible.

### 2.6 Why only ONE mutex? (deadlock)

With two locks, A and B: thread 1 holds A and wants B, while thread 2 holds B and wants A. Both wait forever. That's a **deadlock**. With one lock, that's impossible.

We have one more tiny lock, `g_log_mu`, just for printing to the console. Rule: you may take it *while holding* `g_mu`, never the other way round, and you never lock anything while holding it. A fixed order means no deadlock.

Trade-off: everyone takes turns on `g_mu`. Every critical section is tiny (microseconds), so for a chat app it doesn't matter.

![locks](diagrams/concurrency.svg)

### 2.7 Condition variables

At shutdown, the main thread must **wait until every client thread has finished**. It could loop asking "done yet? done yet?", but that wastes CPU. A **condition variable** lets it sleep until someone says "something changed, check again":

```cpp
g_cv.wait_for(lk, std::chrono::seconds(5), [] { return g_active == 0; });
```

- `wait_for` **releases `g_mu` while sleeping**. That matters, because client threads need `g_mu` to clean up.
- Each thread, after cleanup, calls `g_cv.notify_all()` ("check again").
- The `[] { return g_active == 0; }` part is the condition. It's rechecked every time the main thread wakes up, so spurious wake-ups are harmless.
- The 5 seconds is a safety limit, so the server never hangs forever.

### 2.8 Atomics

The client's `g_quitting` is a `std::atomic<bool>`: a variable two threads can read and write safely without a mutex. It's fine for a single flag; for anything bigger (like a map) you need a mutex.

### 2.9 Signals

Ctrl+C sends the process a **signal** (`SIGINT`). The OS interrupts *some thread* wherever it is, even in the middle of a `malloc` or while holding a lock, and runs our handler. Because of that, a handler must do almost nothing. Ours just sets a flag:

```cpp
static volatile sig_atomic_t g_stop = 0;
static void on_signal(int) { g_stop = 1; }
```

`volatile sig_atomic_t` is the one type the C/C++ standards guarantee is safe to write in a handler. The main thread notices the flag and does the actual shutdown.

`SIGPIPE`: by default, writing to a socket whose other end closed **kills your process**. We ignore it (`signal(SIGPIPE, SIG_IGN)`), so `send()` just returns an error instead.

### 2.10 poll()

If the main thread blocked in `accept()`, it would never notice `g_stop` until someone connected. So we call `poll()` with a 500 ms timeout: "wait for a new connection, but at most half a second". Every half second it loops back and checks `g_stop`. That's our "select-based multiplexing" from the spec.

### 2.11 SQLite, prepared statements, SQL injection

SQLite is a whole database in one file (`chat.db`), used through a C library. No database server is needed.

Two tables:

![schema](diagrams/data_model.svg)

`delivered = 0` means "not yet sent to the recipient". That's our message queue. At login we fetch everything with `recipient = me AND delivered = 0`.

**SQL injection.** If we built SQL by gluing strings together:

```cpp
"INSERT INTO messages VALUES('krish','bob','" + body + "')"
```

then a message like `x'); DELETE FROM messages; --` would become real SQL and wipe the table. Even an innocent `don't` would break the query because of the apostrophe.

**Prepared statements** fix this. The SQL has `?` placeholders, and the values are sent separately as pure data:

```cpp
Stmt q("SELECT 1 FROM users WHERE username=?");   // prepare
q.bind(1, user);                                   // fill in the ? as DATA
sqlite3_step(q.s);                                 // run it
```

`sqlite3_exec()` can't do `?`, so we only use it for the schema (fixed text, no user input).

### 2.12 RAII

"Resource Acquisition Is Initialization": the **constructor grabs** a resource, and the **destructor frees** it. C++ always runs destructors when a variable goes out of scope, on *every* path, including early `return`s. So you can't forget to clean up.

- `std::lock_guard`: constructor locks, destructor unlocks.
- Our `Stmt` in `db.cpp`: constructor `prepare`s, destructor `finalize`s. Without it, every early `return` in a DB function would need its own `sqlite3_finalize`, and forgetting one leaks memory.

### 2.13 Headers, source files, compiling, linking, make

- Each `.cpp` is compiled **alone** into a `.o` object file.
- When `commands.cpp` calls `db_store()`, the compiler needs to know it exists and what types it takes. The **header** (`db.h`) tells it. `#include` pastes the header in.
- The **linker** then joins all the `.o` files and connects each call to the real function body. If a body is missing, you get `undefined reference to ...`. That's a link error, not a compile error.
- `static` on a function or variable in a `.cpp` = private to that file. `extern` in a header = "this variable exists, defined in another file".
- `make` only recompiles files that changed (it compares timestamps), using the dependency lines in the `Makefile`.

![build](diagrams/build.svg)

---

## 3. Tour of the files (read them in this order)

| # | File | Lines to really understand |
|---|---|---|
| 1 | `net.h` / `net.cpp` | `send_all` (loop until everything is sent), `recv_line` (buffer + framing), `connect_to`, `listen_on` |
| 2 | `client.cpp` | phase 1 waits for `connect`; phase 2 starts the receiver thread; `g_quitting`; why the receiver uses `std::_Exit` |
| 3 | `server.cpp` | `VALID_USERS`; signal setup; the `poll` + `accept` loop; the shutdown steps at the end of `main` |
| 4 | `session.h` / `session.cpp` | the shared globals; `handle_client` (login → loop → cleanup); `start_client_thread`; `shutdown_all_clients` |
| 5 | `commands.cpp` | `try_login`; `handle_command` (the dispatcher); each `cmd_*`; `deliver_if_online_locked` |
| 6 | `db.h` / `db.cpp` | the schema; `Stmt`; each query, especially `db_history` and its `?1`/`?2` |
| 7 | `tests/` | how each layer tests things (section 5) |

Small things that people will ask about:

- **`_locked` suffix** (`deliver_if_online_locked`): "call me only while holding `g_mu`". Functions without it lock for themselves.
- **`++g_active` happens before the thread starts** (`start_client_thread`). If it were done inside the thread, shutdown could check `g_active == 0` in the gap before the new thread ran, and miss it.
- **Cleanup erases from `g_online` *before* `close(fd)`**, under the lock. That's the fd-reuse race from 2.5.
- **`detach()`**: we don't `join()` threads; the counter plus condition variable replaces joining.
- **Why `std::_Exit(0)` in the client's receiver?** When the server disconnects, the main thread is stuck in `getline()` waiting for the keyboard and can't be woken. So the receiver ends the whole process. It flushes `cout` first because `_Exit` skips normal cleanup.

---

## 4. Walkthroughs

### 4.1 Logging in

![login](diagrams/seq_login.svg)

1. You type `connect 192.168.1.5 krish`. The client opens a TCP connection and sends `krish\n` as the first line.
2. The server's main thread `accept()`s and starts a thread for this connection.
3. That thread reads the first line, locks `g_mu`, and checks: is `krish` in the `users` table? Is krish already in `g_online`?
4. Bad → error message, close the socket. The client's receiver sees the close, prints it, and exits.
5. Good → `g_online["krish"] = fd`, welcome message, then every unread message (`delivered = 0`), marking each as delivered.

### 4.2 Sending a message

![send](diagrams/seq_sendmessage.svg)

The key idea: **store first, then try to deliver.** The DB row exists before we touch the network, so a failed send never loses a message. It just stays `delivered = 0` and goes out at the next login.

Second idea: **krish's thread writes directly to bob's socket.** bob's thread is busy waiting for bob to type. That's safe only because every send happens under `g_mu`.

### 4.3 Server shutdown (Ctrl+C)

![shutdown](diagrams/seq_shutdown.svg)

1. Signal handler sets `g_stop`. Within 500 ms, `poll()` returns and the loop ends.
2. Close the listening socket, so no new people come in.
3. Lock, then for every open socket: send `Server shutting down...` and call `shutdown(fd, SHUT_RDWR)`. That wakes every thread stuck in `recv()` (it returns 0) and makes every client exit.
4. Wait on the condition variable until `g_active == 0` (max 5 s).
5. Close the DB, print `Bye.`

### 4.4 A stuck client

If bob's laptop freezes, his socket stops being read. The OS buffers about 2 MB for him, and after that `send()` blocks. Since we send while holding `g_mu`, everybody would wait. Two defences:

- 5-second send timeout (`SO_SNDTIMEO`), so a send gives up instead of waiting forever.
- When a send fails, we `shutdown()` bob's socket. His thread wakes up and cleans him out of `g_online`. The message stays pending for his next login. So at most one 5-second hiccup, ever.

---

## 5. The tests, explained

![tests](diagrams/tests.svg)

`tests/check.h` is our 20-line "framework": `CHECK(condition)` counts passes and prints the file and line of any failure.

1. **`test_db.cpp`** opens the DB as `":memory:"`, a database that lives only in RAM, so each run starts empty and leaves no file. It tests every `db_*` function, plus SQL injection.
2. **`test_commands.cpp`** tests the real command code **without a server**. `socketpair()` makes two connected sockets inside one process. We pretend one end is "the client's socket" that the server code writes to, and read the other end to see exactly what a user would see. It even tests the dead-client path by closing bob's end.
3. **`system_test.sh`** starts the real server and 7 real clients, scripts their typing with `echo` + `sleep`, sends Ctrl+C (`kill -INT`), then `grep`s everyone's output for what should be there. It covers 5+ concurrent users, 60 simultaneous messages, offline delivery, rejected logins, and the shutdown broadcast.

---

## 6. Demo script for the presentation

Spec checklist: run server, 5+ clients, send/receive, history + delete, shutdown broadcast, concurrency, run tests.

1. `make clean && make`, which shows it builds cleanly from the Moodle download.
2. Terminal 1: `./build/server`. Point at the printed addresses.
3. Five clients (five terminals or five laptops): `connect <ip> krish`, `bob`, `carol`, `dave`, `eve`. Point at the `[log]` lines on the server.
4. `getuserlist` → shows 5 online.
5. krish: `sendmessage bob hi bob` → bob sees `Message from krish: hi bob` instantly.
6. Offline delivery: krish `sendmessage frank are you there`, then open a new client as `frank`, who sees `1 unread message(s)`.
7. Errors: `sendmessage zed hi` (invalid user); a 2nd client as `krish` (duplicate rejected); `connect <ip> nobody` (invalid user, client exits).
8. bob: `getmessages krish` → history with timestamps. `deletemessages krish` → deleted. `getmessages krish` → empty.
9. Ctrl+C on the server → every client prints `Server shutting down...` and exits.
10. `make test` → all PASS. Mention the 60 concurrent messages test for "concurrent operations".

---

## 7. Change it live (likely demo requests)

The spec says we may be asked to **modify code on the spot**. Practise these.

**Add a user:** add the name to `VALID_USERS` in `server.cpp`, then `make`, then restart the server. (The users table is reloaded at every start.)

**Add a command**, e.g. `whoami`: in `commands.cpp`, add a branch to `handle_command`:

```cpp
  else if (cmd == "whoami")
    reply(fd, "[server] You are " + user + "\n");
```

and add it to `HELP_TEXT`. `reply()` takes the lock for you.

**Change the incoming message format:** it lives in one place, `deliver_if_online_locked` in `commands.cpp`:

```cpp
"Message from " + m.sender + ": " + m.body + "\n"
```

**Tell everyone when someone logs in:** in `try_login` (already holding `g_mu`), after `g_online[name] = fd;`:

```cpp
  for (const auto &entry : g_online)
    if (entry.first != name)
      send_all(entry.second, "[server] " + name + " joined\n");
```

**Change the default port:** `8080` appears in `main` of both `server.cpp` and `client.cpp` (or just pass it: `./build/server 9000`, `./build/client 9000`).

**Change the stuck-client timeout:** `timeval tv{5, 0};` in `handle_client` (`session.cpp`); the shutdown wait is `std::chrono::seconds(5)` in `shutdown_all_clients`.

After any change: `make && make test`.

---

## 8. Viva Q&A cheat sheet

**Q: Why threads and not `fork()` (processes) per client?**  
Threads share memory, so every handler can see the online list and the one DB connection directly. With processes we'd need extra IPC (pipes or shared memory) just to share "who is online".

**Q: How many clients can it handle?**  
One thread each, so it's limited by OS limits on threads and file descriptors (thousands). The `listen` backlog of 10 only limits connections waiting to be accepted at the same instant, not total clients. We tested 7 at once plus 60 simultaneous messages.

**Q: Which data is shared and how is it protected?**  
`g_online`, `g_fds`, `g_active`, the DB connection, and all socket writes, all under `g_mu`. Console output is under `g_log_mu`. See section 2.5 and DESIGN section 7.

**Q: Why hold the lock while sending?**  
To stop the fd-reuse race (section 2.5) and to keep "check online → store → send → mark delivered" atomic.

**Q: Isn't one lock slow?**  
Critical sections are microseconds, and nobody holds the lock while waiting for input. The only risk is a stuck client, which is bounded by the 5 s timeout and then disconnected (section 4.4). Per-client locks would remove that, at the cost of complexity.

**Q: Can it deadlock?**  
No. Effectively one lock; the second (`g_log_mu`) is always taken after `g_mu` and nothing is locked while holding it.

**Q: What happens if bob is offline?**  
The message is stored with `delivered = 0` and sent at his next login, oldest first.

**Q: What if bob disconnects while krish is sending to him?**  
Either bob's cleanup ran first (he's not in `g_online`, so the message is stored as offline) or krish's send ran first (it's delivered). The lock makes it one or the other, never half.

**Q: Why store before sending?**  
So a failed or interrupted send never loses the message.

**Q: How does Ctrl+C on the server reach every client?**  
Handler sets a flag → main loop sees it → broadcast + `shutdown()` every socket → threads wake and clean up → condition variable wait → DB closed.

**Q: Why can't the signal handler do the shutdown itself?**  
It might interrupt a thread that holds `g_mu` or is inside `malloc`, and doing real work there could deadlock or corrupt memory. Only async-signal-safe operations are allowed, so we set a `sig_atomic_t` flag.

**Q: Why `poll()` before `accept()`?**  
So the main thread wakes up every 500 ms to check the stop flag instead of blocking in `accept()` forever.

**Q: What does `shutdown(fd, SHUT_RDWR)` do vs `close(fd)`?**  
`shutdown` ends the connection in both directions but keeps the fd number valid. The thread blocked in `recv()` wakes with 0 and does the proper cleanup (which then `close`s). Calling `close` from another thread could free the fd number while that thread still uses it.

**Q: How is the protocol unambiguous?**  
One message per line, ended by `\n`; first word is the command; users can't type a newline into a message; lines over 4096 bytes are rejected. The first line of every connection is the username.

**Q: What is a prepared statement / SQL injection?**  
Section 2.11. Values are bound to `?` as data, never parsed as SQL. We test it with `x'); DROP TABLE users; --`.

**Q: What is RAII? Where do you use it?**  
Constructor acquires, destructor releases. `std::lock_guard` (mutex) and our `Stmt` (SQLite statements).

**Q: Why detach threads instead of joining them?**  
Threads end at unpredictable times; joining would need a list and a reaper. We count them (`g_active`) and wait on a condition variable at shutdown instead.

**Q: Why does the client need two threads?**  
It waits for keyboard and network at the same time (section 2.4).

**Q: Where is the message queue?**  
In the database: `delivered = 0` rows for that recipient. It survives restarts, and there's no separate in-memory copy to get out of sync.

**Q: Does deleting messages delete them for the other user too?**  
Yes: there's one copy on the server and the spec says delete from the server-side database.

**Q: What does "delivered" really mean?**  
Handed to the OS (the recipient's socket buffer). If the recipient's client crashes before printing, it's marked delivered but still visible in `getmessages`.

**Q: Why SQLite instead of a text file?**  
Free persistence, crash safety, queries (history, unread, delete) in one line of SQL each, and an index for fast unread lookup.

**Q: Why `std::map` for the online list?**  
Fast lookup by name, and it's sorted, so `getuserlist` comes out alphabetical.

**Q: How does a client know the login failed?**  
The server sends the reason, then closes the connection. The client's receiver sees the close and exits.

**Q: Why does the server print multiple IP addresses?**  
It listens on all interfaces (`0.0.0.0`), so each network card has its own address. Clients on the LAN use the Wi-Fi one.

**Q: How did you test concurrency?**  
`system_test.sh`: three clients each send 20 messages to the same user at once, and all 60 must arrive. Plus 5+ users online together, and Ctrl+C with everyone connected.

**Q: macOS?**  
macOS lacks `MSG_NOSIGNAL`, so `net.cpp` defines it as 0 there, and both programs ignore `SIGPIPE` instead. Everything else is standard POSIX.

---

## 9. Glossary

| Term | Meaning |
|---|---|
| fd / file descriptor | An `int` the OS gives you for an open file or socket |
| socket | Endpoint of a network connection |
| TCP | Reliable, ordered byte stream between two sockets |
| framing | Marking where one message ends (we use `\n`) |
| blocking call | A call that sleeps until something happens (`recv`, `accept`, `getline`) |
| thread | A line of execution inside a process; shares memory with the others |
| race condition | Bug where the result depends on thread timing |
| critical section | Code that touches shared data; run under a lock |
| mutex | Lock that only one thread can hold at a time |
| deadlock | Threads waiting on each other forever |
| condition variable | Lets a thread sleep until another thread says "check again" |
| atomic | Variable that's safe to read and write from several threads without a lock |
| signal | OS notification to a process (Ctrl+C = `SIGINT`) |
| `poll()` | Wait for activity on sockets, with a timeout |
| RAII | Constructor acquires, destructor releases |
| prepared statement | SQL with `?` placeholders, values bound separately |
| SQL injection | Attack where user text gets run as SQL |
| object file (`.o`) | Compiled code from one `.cpp`, not yet linked |
| linker | Joins `.o` files and libraries into a program |
| `socketpair()` | Two connected sockets inside one process (used in tests) |

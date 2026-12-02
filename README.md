# CSIT203 Client-Server Group Project

Multi-user chat: a multi-threaded C++ server with SQLite storage, and a two-threaded command-line client.

## Build and run

```bash
make                     # builds build/server and build/client
./build/server [port]    # default 8080; Ctrl+C to shut down
./build/client [port]    # then: connect <server IP> <username>
make test                # unit, component and system tests
```

Needs a C++17 compiler and SQLite (`sudo apt install libsqlite3-dev` on Ubuntu; included with Xcode Command Line Tools on macOS).

Valid users: `krish, bob, carol, dave, eve, frank` (edit `VALID_USERS` in `server.cpp`).

Client commands: `sendmessage <user> <message>`, `getmessages <user>`, `deletemessages <user>`, `getuserlist`, `shutdown`, `help`.

## Documents

- [`docs/DESIGN.md`](docs/DESIGN.md) ([PDF](docs/DESIGN.pdf)): design document: architecture, protocol, concurrency, testing
- [`docs/GUIDE.md`](docs/GUIDE.md) ([PDF](docs/GUIDE.pdf)): plain-language guide to every part of the project, demo script, Q&A
- `docs/diagrams/`: diagram sources; regenerate with `docs/diagrams/render.sh` (needs Graphviz)

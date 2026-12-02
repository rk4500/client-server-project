# Build:  make          (creates build/server and build/client)
# Run:    ./build/server   and   ./build/client
# Test:   make test
# Clean:  make clean    (deletes build/)
# Needs the SQLite dev package for the server (Ubuntu: sudo apt install libsqlite3-dev).
#
# Each .cpp is compiled on its own into a .o (object file), then the .o files
# are linked into a program. Only files that changed get recompiled.
# Everything generated goes in build/, so the source folder stays clean.

CXXFLAGS = -std=c++17 -Wall -Wextra -O2 -pthread

SERVER_OBJS = build/server.o build/session.o build/commands.o build/db.o build/net.o
CLIENT_OBJS = build/client.o build/net.o

all: build/server build/client

# Link step. Only the server needs SQLite (-lsqlite3).
build/server: $(SERVER_OBJS)
	$(CXX) $(CXXFLAGS) $(SERVER_OBJS) -o build/server -lsqlite3

build/client: $(CLIENT_OBJS)
	$(CXX) $(CXXFLAGS) $(CLIENT_OBJS) -o build/client

# Compile step: build/X.o is made from X.cpp ($< = the .cpp, $@ = the .o).
build/%.o: %.cpp
	@mkdir -p build
	$(CXX) $(CXXFLAGS) -c $< -o $@

# Which headers each .o includes, so editing a header recompiles its users.
build/server.o:   server.cpp db.h net.h session.h
build/session.o:  session.cpp session.h commands.h net.h
build/commands.o: commands.cpp commands.h db.h net.h session.h
build/db.o:       db.cpp db.h
build/net.o:      net.cpp net.h
build/client.o:   client.cpp net.h

# ---- tests:  make test
# Unit tests link only the .o files they test, plus the test's own main().
build/test_db: build/test_db.o build/db.o
	$(CXX) $(CXXFLAGS) build/test_db.o build/db.o -o build/test_db -lsqlite3

TEST_COMMANDS_OBJS = build/test_commands.o build/commands.o build/session.o build/db.o build/net.o
build/test_commands: $(TEST_COMMANDS_OBJS)
	$(CXX) $(CXXFLAGS) $(TEST_COMMANDS_OBJS) -o build/test_commands -lsqlite3

build/%.o: tests/%.cpp
	@mkdir -p build
	$(CXX) $(CXXFLAGS) -c $< -o $@

build/test_db.o:       tests/test_db.cpp tests/check.h db.h
build/test_commands.o: tests/test_commands.cpp tests/check.h commands.h db.h session.h

test: all build/test_db build/test_commands
	./build/test_db
	./build/test_commands
	tests/system_test.sh

clean:
	rm -rf build

.PHONY: all clean test

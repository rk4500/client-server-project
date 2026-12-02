# Build:  make          (builds ./server and ./client)
# Clean:  make clean
# Needs the SQLite dev package for the server (Ubuntu: sudo apt install libsqlite3-dev).

CXXFLAGS = -std=c++17 -Wall -Wextra -O2 -pthread

all: server client

server: server.cpp common.h
	$(CXX) $(CXXFLAGS) server.cpp -o server -lsqlite3

client: client.cpp common.h
	$(CXX) $(CXXFLAGS) client.cpp -o client

clean:
	rm -f server client

.PHONY: all clean

# Build:  make          (builds ./server and ./client)
# Clean:  make clean
# Needs the SQLite dev package for the server (Ubuntu: sudo apt install libsqlite3-dev).
#
# Each .cpp is compiled on its own into a .o (object file), then the .o files
# are linked into a program. Only files that changed get recompiled.

CXXFLAGS = -std=c++17 -Wall -Wextra -O2 -pthread

SERVER_OBJS = server.o session.o commands.o db.o net.o
CLIENT_OBJS = client.o net.o

all: server client

# Link step. Only the server needs SQLite (-lsqlite3).
server: $(SERVER_OBJS)
	$(CXX) $(CXXFLAGS) $(SERVER_OBJS) -o server -lsqlite3

client: $(CLIENT_OBJS)
	$(CXX) $(CXXFLAGS) $(CLIENT_OBJS) -o client

# Compile step: any X.o is built from X.cpp ($< = the .cpp, $@ = the .o).
%.o: %.cpp
	$(CXX) $(CXXFLAGS) -c $< -o $@

# Which headers each .o includes, so editing a header recompiles its users.
server.o:   server.cpp db.h net.h session.h
session.o:  session.cpp session.h commands.h net.h
commands.o: commands.cpp commands.h db.h net.h session.h
db.o:       db.cpp db.h
net.o:      net.cpp net.h
client.o:   client.cpp net.h

clean:
	rm -f server client *.o

.PHONY: all clean

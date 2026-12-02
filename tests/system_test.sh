#!/usr/bin/env bash
# End-to-end test: real server + 7 real clients over TCP.
# Covers: 5+ concurrent clients, live and offline delivery, history, delete,
# rejected logins, concurrent sends, and the server shutdown broadcast.
#
# Run from the project root after `make`:   tests/system_test.sh [port]

PORT=${1:-9199}
ROOT=$(pwd)
SERVER="$ROOT/build/server"
CLIENT="$ROOT/build/client"
TMP=$(mktemp -d) # server's chat.db and all output go here
pass=0
fail=0

if [ ! -x "$SERVER" ] || [ ! -x "$CLIENT" ]; then
  echo "Build first: make"
  exit 1
fi

# check <file> <text> <description>: PASS if the file contains the text.
check() {
  if grep -qF -- "$2" "$TMP/$1"; then
    echo "PASS  $3"
    pass=$((pass + 1))
  else
    echo "FAIL  $3   (expected '$2' in $1)"
    fail=$((fail + 1))
  fi
}

# check_count <file> <text> <n> <description>: text appears exactly n times.
check_count() {
  local got
  got=$(grep -cF -- "$2" "$TMP/$1")
  if [ "$got" -eq "$3" ]; then
    echo "PASS  $4"
    pass=$((pass + 1))
  else
    echo "FAIL  $4   (expected $3, got $got)"
    fail=$((fail + 1))
  fi
}

# Start the server in the temp dir so it uses a fresh chat.db.
(cd "$TMP" && exec "$SERVER" "$PORT") > "$TMP/server.out" 2>&1 &
SERVER_PID=$!
sleep 0.5

# Each client is a script of commands with pauses, piped into ./client.
# The final long sleep keeps them connected until the server shuts down.
{
  echo "connect 127.0.0.1 krish"; sleep 1
  echo "getuserlist"; sleep 0.3
  echo "sendmessage bob hello bob"; sleep 6
} | "$CLIENT" "$PORT" > "$TMP/krish.out" 2>&1 &

{
  echo "connect 127.0.0.1 bob"; sleep 1.8
  echo "getmessages krish"; sleep 0.3
  echo "deletemessages krish"; sleep 0.3
  echo "getmessages krish"; sleep 6
} | "$CLIENT" "$PORT" > "$TMP/bob.out" 2>&1 &

# carol, dave and eve each fire 20 messages at krish at the same time.
for u in carol dave eve; do
  {
    echo "connect 127.0.0.1 $u"; sleep 1.5
    for i in $(seq 1 20); do echo "sendmessage krish $u-$i"; done
    # eve also messages frank, who is offline until later.
    if [ "$u" = eve ]; then echo "sendmessage frank hi frank"; fi
    sleep 6
  } | "$CLIENT" "$PORT" > "$TMP/$u.out" 2>&1 &
done

sleep 0.2
{
  echo "connect 127.0.0.1 nobody"; sleep 1       # not a valid user
} | "$CLIENT" "$PORT" > "$TMP/invalid.out" 2>&1 &
sleep 1
{
  echo "connect 127.0.0.1 krish"; sleep 1        # krish already online
} | "$CLIENT" "$PORT" > "$TMP/duplicate.out" 2>&1 &

sleep 1.5
{
  echo "connect 127.0.0.1 frank"; sleep 6        # 6th concurrent user
} | "$CLIENT" "$PORT" > "$TMP/frank.out" 2>&1 &

sleep 2
kill -INT "$SERVER_PID" # same as Ctrl+C
wait "$SERVER_PID"
sleep 0.5

echo "--- results"
check krish.out "Logged in as krish"            "krish logs in"
check krish.out "Online users (5)"              "getuserlist shows 5 concurrent users"
check bob.out   "Message from krish: hello bob" "bob receives krish's message live"
check bob.out   "krish: hello bob"              "getmessages shows history"
check bob.out   "Deleted 1 message(s) with krish" "deletemessages deletes"
check bob.out   "No messages with krish"        "history is empty after delete"
check_count krish.out "Message from carol:" 20  "krish gets all 20 concurrent messages from carol"
check_count krish.out "Message from dave:"  20  "krish gets all 20 concurrent messages from dave"
check_count krish.out "Message from eve:"   20  "krish gets all 20 concurrent messages from eve"
check invalid.out   "Invalid username: nobody"  "unknown user is rejected"
check invalid.out   "disconnected from server"  "rejected client exits"
check duplicate.out "krish is already logged in" "duplicate session is rejected"
check eve.out   "frank is offline. Saved"       "message to offline user is stored"
check frank.out "Logged in as frank"            "6th user logs in"
check frank.out "1 unread message(s)"           "frank gets unread count at login"
check frank.out "Message from eve: hi frank"    "frank gets the offline message"
for u in krish bob carol dave eve frank; do
  check "$u.out" "Server shutting down..."      "$u gets the shutdown broadcast"
done
check server.out "krish connected from"         "server logs connections"
check server.out "Bye."                         "server exits cleanly"

rm -rf "$TMP"
echo "system_test: $pass passed, $fail failed"
[ "$fail" -eq 0 ]

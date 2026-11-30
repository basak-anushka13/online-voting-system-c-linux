#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
PORT=${VOTING_TEST_PORT:-18080}
TMP=$(mktemp -d)
SERVER_PID=
cleanup() {
  if [ -n "$SERVER_PID" ]; then
    kill "$SERVER_PID" 2>/dev/null || true
    wait "$SERVER_PID" 2>/dev/null || true
  fi
  rm -rf "$TMP"
}
trap cleanup EXIT INT TERM
export VOTING_DATA_DIR="$TMP/data"
export VOTING_ADMIN_TOKEN="integration-test-admin-token"
export VOTING_TEST_PORT="$PORT"
NOW=$(date +%s)
./server "$PORT" "$((NOW - 5))" "$((NOW + 600))" >"$TMP/server.out" 2>"$TMP/server.err" &
SERVER_PID=$!
ready=0
i=0
while [ "$i" -lt 50 ]; do
  if ./integration-test --probe >/dev/null 2>&1; then
    ready=1
    break
  fi
  if ! kill -0 "$SERVER_PID" 2>/dev/null; then
    cat "$TMP/server.err"
    exit 1
  fi
  i=$((i + 1))
  sleep 0.1
done
if [ "$ready" -ne 1 ]; then
  echo "Server did not become ready on port $PORT" >&2
  cat "$TMP/server.err"
  exit 1
fi
./integration-test
printf 'STATS\nQUIT\n' | ./client 127.0.0.1 "$PORT" >"$TMP/client.out"
grep -q 'REGION name=' "$TMP/client.out"
grep -q 'OK Bye' "$TMP/client.out"
grep -q 'event=client_connected' "$VOTING_DATA_DIR/audit.log"
grep -q '127.0.0.1' "$VOTING_DATA_DIR/audit.log"
grep -q 'event=vote .*detail=accepted' "$VOTING_DATA_DIR/audit.log"

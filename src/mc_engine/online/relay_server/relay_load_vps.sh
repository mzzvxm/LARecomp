#!/usr/bin/env bash
# Short relay capacity run on a throwaway loopback relay.
# Usage: relay_load_vps.sh <relay-capacity-src.tar.gz> [result.jsonl]
# The source archive holds src/mc_engine/online/... and thirdparty/monocypher/...
# The script checks ports 34000/34001, builds the relay with the test-only
# counters and the load tool, runs two room sizes at one traffic shape with
# nice, writes the JSON lines, then stops the relay and removes its temp folder.
set -uo pipefail

SRC_TAR=${1:-relay-capacity-src.tar.gz}
OUT=${2:-"$PWD/relay-capacity-vps.jsonl"}
if [ ! -f "$SRC_TAR" ]; then
  echo "usage: $0 <relay-capacity-src.tar.gz> [result.jsonl]" >&2
  exit 2
fi
TMP=$(mktemp -d /tmp/relay-capacity.XXXXXX) || exit 1
RELAY_PID=""
TOOL_PID=""
cleanup() {
  if [ -n "$TOOL_PID" ] && kill -0 "$TOOL_PID" 2>/dev/null; then
    kill "$TOOL_PID" 2>/dev/null || true
    wait "$TOOL_PID" 2>/dev/null || true
  fi
  if [ -n "$RELAY_PID" ] && kill -0 "$RELAY_PID" 2>/dev/null; then
    kill "$RELAY_PID" 2>/dev/null || true
    wait "$RELAY_PID" 2>/dev/null || true
  fi
  rm -rf "$TMP"
}
trap cleanup EXIT INT TERM
ulimit -n 65536 2>/dev/null || ulimit -n "$(ulimit -Hn)" 2>/dev/null || true

cat > "$TMP/portcheck.cpp" <<'EOF'
#include <arpa/inet.h>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
int main() {
  const int ports[] = {34000, 34001};
  for (int port : ports) {
    for (int type : {SOCK_DGRAM, SOCK_STREAM}) {
      int s = socket(AF_INET, type, type == SOCK_DGRAM ? IPPROTO_UDP : IPPROTO_TCP);
      if (s < 0) return 1;
      sockaddr_in a{};
      a.sin_family = AF_INET;
      a.sin_addr.s_addr = htonl(INADDR_ANY);
      a.sin_port = htons(static_cast<uint16_t>(port));
      const bool busy = bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0;
      close(s);
      if (busy) {
        std::fprintf(stderr, "port %d/%s is busy\n", port, type == SOCK_DGRAM ? "udp" : "tcp");
        return 1;
      }
    }
  }
  return 0;
}
EOF
g++ -O2 "$TMP/portcheck.cpp" -o "$TMP/portcheck" || exit 1
"$TMP/portcheck" || { echo "ports 34000/34001 are not free; not starting" >&2; exit 1; }

mkdir -p "$TMP/src" "$TMP/build" "$TMP/data"
tar xzf "$SRC_TAR" -C "$TMP/src" || exit 1
O="$TMP/src/src/mc_engine/online"
gcc -O2 -DNDEBUG -c "$TMP/src/thirdparty/monocypher/monocypher.c" -o "$TMP/build/monocypher.o" || exit 1
g++ -std=c++23 -O2 -DNDEBUG -DLARECOMP_RELAY_TESTING -DLARECOMP_SERVER_VERSION='"relay-load"' \
  -pthread -I "$O" "$O/relay_server/relay_server.cpp" "$TMP/build/monocypher.o" \
  -o "$TMP/build/relay_server" || exit 1
g++ -std=c++23 -O2 -DNDEBUG -pthread "$O/relay_server/relay_load_tool.cpp" \
  -o "$TMP/build/relay_load_tool" || exit 1

cat > "$TMP/data/server.toml" <<'EOF'
name = "Relay Capacity Test"
identity_master_key = ""
master = ""
max_peers_per_ip = 4096
limit_peer_pps = 5000
limit_discovery_pps = 50
limit_unanswered_pps = 200
EOF

nice -n 10 "$TMP/build/relay_server" --bind 127.0.0.1 --port 34000 --data-dir "$TMP/data" \
  > "$TMP/relay.log" 2>&1 &
RELAY_PID=$!
for _ in $(seq 1 200); do
  [ -s "$TMP/data/relay_admin.key" ] && break
  if ! kill -0 "$RELAY_PID" 2>/dev/null; then
    echo "relay exited before ready" >&2
    cat "$TMP/relay.log" >&2
    exit 1
  fi
  sleep 0.05
done
if [ ! -s "$TMP/data/relay_admin.key" ]; then
  echo "relay did not create its admin key" >&2
  exit 1
fi

: > "$TMP/results.jsonl"
for ROOM_SIZE in 8 16; do
  nice -n 10 "$TMP/build/relay_load_tool" \
    --relay-port 34000 --relay-http-port 34001 \
    --relay-admin-key-file "$TMP/data/relay_admin.key" --relay-pid "$RELAY_PID" \
    --room-size "$ROOM_SIZE" --unicast-pps 20 --broadcast-pps 1 --size 600 \
    --search-share 0.05 --search-rate 0.2 --rooms-schedule "1,2,4,8,16,32" \
    --warmup-sec 0.5 --measure-sec 2 --drain-ms 250 \
    --send-threads 2 --recv-threads 2 \
    --stop-relay-cpu 0.95 --stop-loss 0.01 --stop-p99-ms 50 --ready-timeout 15 \
    >> "$TMP/results.jsonl" &
  TOOL_PID=$!
  wait "$TOOL_PID"
  rc=$?
  TOOL_PID=""
  if [ "$rc" -ne 0 ]; then
    echo "load tool failed for room size $ROOM_SIZE (rc $rc)" >&2
  fi
done
cp "$TMP/results.jsonl" "$OUT"
echo "wrote $OUT"

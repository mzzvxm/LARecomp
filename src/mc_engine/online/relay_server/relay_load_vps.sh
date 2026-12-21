#!/usr/bin/env bash
# Short relay capacity run on throwaway loopback relays.
# Usage: relay_load_vps.sh <relay-capacity-src.tar.gz> [result.jsonl]
# SEARCH_ROUTING=all|shadow|hosts (default all) is written to server.toml and
# recorded as configured_search_routing in every result line.
# The source archive holds src/mc_engine/online/... and thirdparty/monocypher/...
# For each room size (8, 16) and payload size (200, 600) this starts a fresh
# relay on a fresh data directory, runs the short sweep under nice, writes the
# JSON lines, then stops everything and removes the temporary folder.
set -uo pipefail

SRC_TAR=${1:-relay-capacity-src.tar.gz}
OUT=${2:-"$PWD/relay-capacity-vps.jsonl"}
TOTAL_CAP_SEC=${RELAY_LOAD_CAP_SEC:-720}
TOOL_TIMEOUT_SEC=${RELAY_LOAD_TOOL_TIMEOUT_SEC:-180}
SEARCH_ROUTING=${SEARCH_ROUTING:-all}
case "$SEARCH_ROUTING" in
  all|shadow|hosts) ;;
  *) echo "SEARCH_ROUTING must be all, shadow or hosts" >&2; exit 2 ;;
esac
if [ ! -f "$SRC_TAR" ]; then
  echo "usage: $0 <relay-capacity-src.tar.gz> [result.jsonl]" >&2
  exit 2
fi
TMP=$(mktemp -d /tmp/relay-capacity.XXXXXX) || exit 1
RELAY_WRAP_PID=""
RELAY_PID=""
TOOL_PID=""
FAILED=0
DEADLINE=$(($(date +%s) + TOTAL_CAP_SEC))

remaining() {
  local left=$((DEADLINE - $(date +%s)))
  if [ "$left" -lt 0 ]; then left=0; fi
  echo "$left"
}

stop_pid() {
  local pid=$1
  [ -n "$pid" ] || return 0
  if kill -0 "$pid" 2>/dev/null; then
    kill "$pid" 2>/dev/null || true
    for _ in $(seq 1 50); do
      kill -0 "$pid" 2>/dev/null || break
      sleep 0.1
    done
    if kill -0 "$pid" 2>/dev/null; then
      kill -9 "$pid" 2>/dev/null || true
    fi
  fi
  wait "$pid" 2>/dev/null || true
}

cleanup() {
  trap - EXIT INT TERM
  stop_pid "$TOOL_PID"
  TOOL_PID=""
  stop_pid "$RELAY_WRAP_PID"
  RELAY_WRAP_PID=""
  stop_pid "$RELAY_PID"
  RELAY_PID=""
  rm -rf "$TMP"
}
on_int() { cleanup; exit 130; }
on_term() { cleanup; exit 143; }
trap cleanup EXIT
trap on_int INT
trap on_term TERM

run_limited() {
  # Run a command under nice with the remaining overall cap and a per-command cap.
  local cap=$1; shift
  local left
  left=$(remaining)
  local use=$left
  if [ "$cap" -gt 0 ] && [ "$use" -gt "$cap" ]; then use=$cap; fi
  if [ "$use" -le 0 ]; then return 124; fi
  timeout --signal=TERM --kill-after=5s "${use}s" nice -n 10 "$@"
}

wait_child_of() {
  local parent=$1
  local i kids
  for i in $(seq 1 200); do
    kids=$(cat "/proc/$parent/task/$parent/children" 2>/dev/null || true)
    if [ -n "$kids" ]; then
      echo "$kids" | awk '{print $1}'
      return 0
    fi
    sleep 0.01
  done
  return 1
}

# Check ports before starting anything.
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
      int yes = 1;
      setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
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
if ! run_limited 60 g++ -O2 "$TMP/portcheck.cpp" -o "$TMP/portcheck"; then
  echo "port check compile failed or timed out" >&2
  exit 1
fi
if ! "$TMP/portcheck"; then
  echo "ports 34000/34001 are not free; not starting" >&2
  exit 1
fi

mkdir -p "$TMP/src" "$TMP/build"
if [ "$(remaining)" -le 0 ]; then
  echo "time cap reached before build" >&2
  exit 1
fi
if ! run_limited 0 tar xzf "$SRC_TAR" -C "$TMP/src"; then
  echo "cannot extract $SRC_TAR" >&2
  exit 1
fi
O="$TMP/src/src/mc_engine/online"
if ! run_limited 0 gcc -O2 -DNDEBUG -c "$TMP/src/thirdparty/monocypher/monocypher.c" -o "$TMP/build/monocypher.o"; then
  echo "monocypher compile failed or timed out" >&2
  exit 1
fi
if ! run_limited 0 g++ -std=c++23 -O2 -DNDEBUG -DLARECOMP_RELAY_TESTING \
    -ULARECOMP_RELAY_INDEX_CHECKS \
    -DLARECOMP_SERVER_VERSION='"relay-load"' -pthread -I "$O" \
    "$O/relay_server/relay_server.cpp" "$TMP/build/monocypher.o" \
    -o "$TMP/build/relay_server"; then
  echo "relay compile failed or timed out" >&2
  exit 1
fi
if ! run_limited 0 g++ -std=c++23 -O2 -DNDEBUG -pthread \
    "$O/relay_server/relay_load_tool.cpp" -o "$TMP/build/relay_load_tool"; then
  echo "load tool compile failed or timed out" >&2
  exit 1
fi

: > "$TMP/results.jsonl"
run_one() {
  local room_size=$1 payload=$2
  local data="$TMP/data_${room_size}_${payload}"
  local relay_log="$TMP/relay_${room_size}_${payload}.log"
  local tool_log="$TMP/tool_${room_size}_${payload}.log"
  mkdir -p "$data"
  cat > "$data/server.toml" <<EOF
name = "Relay Capacity Test"
identity_master_key = ""
master = ""
max_peers_per_ip = 4096
limit_peer_pps = 5000
limit_discovery_pps = 50
limit_unanswered_pps = 200
search_routing = "$SEARCH_ROUTING"
EOF
  local left
  left=$(remaining)
  if [ "$left" -le 0 ]; then
    echo "time cap reached before room_size=$room_size payload=$payload" >&2
    return 1
  fi
  timeout --signal=TERM --kill-after=5s "${left}s" nice -n 10 \
    "$TMP/build/relay_server" --bind 127.0.0.1 --port 34000 --data-dir "$data" \
    > "$relay_log" 2>&1 &
  RELAY_WRAP_PID=$!
  RELAY_PID=$(wait_child_of "$RELAY_WRAP_PID" || echo "")
  local ready=0
  for _ in $(seq 1 200); do
    if [ -s "$data/relay_admin.key" ]; then ready=1; break; fi
    if [ "$(remaining)" -le 0 ] || ! kill -0 "$RELAY_WRAP_PID" 2>/dev/null; then break; fi
    sleep 0.05
  done
  if [ "$ready" -ne 1 ] || [ -z "$RELAY_PID" ]; then
    echo "relay did not become ready for room_size=$room_size payload=$payload" >&2
    tail -n 20 "$relay_log" >&2 || true
    stop_pid "$RELAY_WRAP_PID"
    RELAY_WRAP_PID=""
    RELAY_PID=""
    return 1
  fi

  local before after rc
  before=$(wc -l < "$TMP/results.jsonl")
  local cap=$TOOL_TIMEOUT_SEC
  left=$(remaining)
  if [ "$left" -lt "$cap" ]; then cap=$left; fi
  if [ "$cap" -le 0 ]; then
    echo "time cap reached before tool room_size=$room_size payload=$payload" >&2
    stop_pid "$RELAY_WRAP_PID"
    RELAY_WRAP_PID=""
    stop_pid "$RELAY_PID"
    RELAY_PID=""
    return 1
  fi
  timeout --signal=TERM --kill-after=5s "${cap}s" nice -n 10 "$TMP/build/relay_load_tool" \
    --relay-port 34000 --relay-http-port 34001 \
    --relay-admin-key-file "$data/relay_admin.key" --relay-pid "$RELAY_PID" \
    --room-size "$room_size" --unicast-pps 20 --broadcast-pps 1 --size "$payload" \
    --search-share 0.05 --search-rate 0.2 --rooms-schedule "1,2,4,8,16,32" \
    --warmup-sec 0.5 --measure-sec 2 --drain-ms 250 \
    --send-threads 2 --recv-threads 2 \
    --routing-label "$SEARCH_ROUTING" \
    --stop-relay-cpu 0.95 --stop-loss 0.01 --stop-p99-ms 50 --ready-timeout 15 \
    >> "$TMP/results.jsonl" 2> "$tool_log" &
  TOOL_PID=$!
  wait "$TOOL_PID"
  rc=$?
  TOOL_PID=""
  after=$(wc -l < "$TMP/results.jsonl")
  stop_pid "$RELAY_WRAP_PID"
  RELAY_WRAP_PID=""
  stop_pid "$RELAY_PID"
  RELAY_PID=""
  if [ "$rc" -ne 0 ] || [ "$after" -le "$before" ]; then
    echo "load run failed for room_size=$room_size payload_bytes=$payload (rc=$rc, steps=$((after - before)))" >&2
    tail -n 20 "$tool_log" >&2 || true
    return 1
  fi
  return 0
}

for ROOM_SIZE in 8 16; do
  for PAYLOAD in 200 600; do
    if ! run_one "$ROOM_SIZE" "$PAYLOAD"; then
      FAILED=1
    fi
  done
done

lines=$(wc -l < "$TMP/results.jsonl")
if [ -s "$TMP/results.jsonl" ]; then
  cp "$TMP/results.jsonl" "$OUT"
fi
if [ "$FAILED" -ne 0 ] || [ "$lines" -le 0 ]; then
  echo "relay_load_vps: one or more runs failed (steps=$lines); see errors above" >&2
  exit 1
fi
echo "wrote $OUT ($lines steps)"

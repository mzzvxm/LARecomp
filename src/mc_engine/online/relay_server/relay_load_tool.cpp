// LARecomp relay load tool. Hosts fake peers on loopback, forms rooms through
// the real discovery handshake, sends game-like traffic inside each room,
// and measures loss, latency, relay CPU/memory and the relay's own counters.
// Never shipped to players.

#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "../protocol/larecomp_net_protocol.h"
#include "relay_load_core.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#ifndef _WIN32
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/epoll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#else
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

using namespace larecomp::net;

namespace {

using namespace relay_load;

constexpr uint16_t kDiscoveryPort = 1001;

#ifdef _WIN32
using socket_t = SOCKET;
constexpr socket_t kInvalidSocket = INVALID_SOCKET;
int LastSocketError() { return WSAGetLastError(); }
bool SocketWouldBlock(int e) { return e == WSAEWOULDBLOCK || e == WSAENOBUFS; }
void CloseSocket(socket_t s) { closesocket(s); }
#else
using socket_t = int;
constexpr socket_t kInvalidSocket = -1;
int LastSocketError() { return errno; }
bool SocketWouldBlock(int e) { return e == EAGAIN || e == EWOULDBLOCK || e == ENOBUFS; }
void CloseSocket(socket_t s) { ::close(s); }
#endif

int64_t NowNs() {
  using namespace std::chrono;
  return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

double NowSec() { return static_cast<double>(NowNs()) / 1e9; }

void SleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

struct Config {
  uint16_t relay_port = 0;
  uint16_t http_port = 0;
  std::string admin_key_file;
  std::string admin_key;
  int relay_pid = 0;
  std::string output_file;
  std::string routing_label;

  int room_size = 8;
  double unicast_pps = 20.0;       // packets/s to each other room member
  double broadcast_pps = 1.0;      // in-room broadcasts/s per player
  int payload_size = 600;
  bool burst = false;              // one packet to every member at once each period
  bool burst_sync = false;         // with burst: every player sends at the same instant
  double search_share = 0.05;      // share of registered peers browsing
  double search_rate = 0.2;        // LAN searches/s per searching peer
  std::vector<int> room_schedule;  // cumulative room targets per step
  int max_peers = 0;               // 0 = derive from the schedule

  double warmup_sec = 1.0;
  double measure_sec = 5.0;
  int drain_ms = 250;
  int socket_buf = 1 << 20;
  int send_threads = 4;
  int recv_threads = 4;
  uint16_t game_port = 3074;
  int register_wave = 200;
  double register_timeout_sec = 15.0;
  double search_retry_ms = 1200.0;
  double stop_relay_cpu = 0.95;
  double stop_loss = 0.01;
  double stop_p99_ms = 50.0;
  double ready_timeout_sec = 10.0;
};

void Usage(const char* argv0) {
  std::fprintf(stderr,
      "usage: %s --relay-port N --relay-http-port N --relay-admin-key-file FILE\n"
      "  [--rooms N | --rooms-schedule R1,R2,...] [--room-size N] [--unicast-pps N]\n"
      "  [--broadcast-pps N] [--burst 0|1|2] (2: all players burst together) [--size BYTES] [--search-share F] [--search-rate F]\n"
      "  [--max-peers N] [--warmup-sec S] [--measure-sec S] [--drain-ms N]\n"
      "  [--send-threads N] [--recv-threads N] [--socket-buf BYTES] [--relay-pid N]\n"
      "  [--register-wave N] [--register-timeout S] [--search-retry-ms N]\n"
      "  [--routing-label TEXT] (recorded as configured_search_routing)\n"
      "  [--stop-relay-cpu F] [--stop-loss F] [--stop-p99-ms N] [--output FILE]\n",
      argv0);
}

bool ParseDouble(const char* s, double* out) {
  char* end = nullptr;
  const double v = std::strtod(s, &end);
  if (!end || *end || !std::isfinite(v)) return false;
  *out = v;
  return true;
}

bool ParseInt(const char* s, int* out) {
  char* end = nullptr;
  const long v = std::strtol(s, &end, 10);
  if (!end || *end) return false;
  *out = static_cast<int>(v);
  return true;
}

bool ParseSchedule(const char* s, std::vector<int>* out) {
  out->clear();
  std::string text(s);
  size_t pos = 0;
  while (pos <= text.size()) {
    const size_t comma = text.find(',', pos);
    const std::string piece =
        comma == std::string::npos ? text.substr(pos) : text.substr(pos, comma - pos);
    if (piece.empty()) return false;
    int value = 0;
    if (!ParseInt(piece.c_str(), &value) || value <= 0) return false;
    if (!out->empty() && value <= out->back()) return false;
    out->push_back(value);
    if (comma == std::string::npos) break;
    pos = comma + 1;
  }
  return !out->empty();
}

bool ParseConfig(int argc, char** argv, Config* c) {
  bool have_rooms = false;
  int rooms = 0;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--help" || a == "-h") {
      Usage(argv[0]);
      std::exit(0);
    }
    if (i + 1 >= argc) {
      std::fprintf(stderr, "relay_load_tool: %s needs a value\n", a.c_str());
      return false;
    }
    const char* v = argv[++i];
    if (a == "--relay-port") {
      int n = 0;
      if (!ParseInt(v, &n) || n <= 0 || n >= 65535) return false;
      c->relay_port = static_cast<uint16_t>(n);
    } else if (a == "--relay-http-port") {
      int n = 0;
      if (!ParseInt(v, &n) || n <= 0 || n > 65535) return false;
      c->http_port = static_cast<uint16_t>(n);
    } else if (a == "--relay-admin-key-file") {
      c->admin_key_file = v;
    } else if (a == "--relay-admin-key") {
      c->admin_key = v;
    } else if (a == "--relay-pid") {
      if (!ParseInt(v, &c->relay_pid) || c->relay_pid <= 0) return false;
    } else if (a == "--output") {
      c->output_file = v;
    } else if (a == "--routing-label") {
      c->routing_label = v;
      if (c->routing_label.size() > 16 ||
          !std::all_of(c->routing_label.begin(), c->routing_label.end(), [](char ch) {
            return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                   (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
          }))
        return false;
    } else if (a == "--room-size") {
      if (!ParseInt(v, &c->room_size) || c->room_size < 2 || c->room_size > 31) return false;
    } else if (a == "--burst") {
      int n = 0;
      if (!ParseInt(v, &n) || n < 0 || n > 2) return false;
      c->burst = n >= 1;
      c->burst_sync = n == 2;
    } else if (a == "--unicast-pps") {
      if (!ParseDouble(v, &c->unicast_pps) || c->unicast_pps < 0) return false;
    } else if (a == "--broadcast-pps") {
      if (!ParseDouble(v, &c->broadcast_pps) || c->broadcast_pps < 0) return false;
    } else if (a == "--size") {
      if (!ParseInt(v, &c->payload_size) || c->payload_size < static_cast<int>(sizeof(PacketHeader)) ||
          c->payload_size > static_cast<int>(kMaxInner))
        return false;
    } else if (a == "--search-share") {
      if (!ParseDouble(v, &c->search_share) || c->search_share < 0 || c->search_share > 1) return false;
    } else if (a == "--search-rate") {
      if (!ParseDouble(v, &c->search_rate) || c->search_rate < 0) return false;
    } else if (a == "--rooms") {
      if (!ParseInt(v, &rooms) || rooms <= 0) return false;
      have_rooms = true;
    } else if (a == "--rooms-schedule") {
      if (!ParseSchedule(v, &c->room_schedule)) return false;
    } else if (a == "--max-peers") {
      if (!ParseInt(v, &c->max_peers) || c->max_peers <= 0 || c->max_peers > 4096) return false;
    } else if (a == "--warmup-sec") {
      if (!ParseDouble(v, &c->warmup_sec) || c->warmup_sec < 0) return false;
    } else if (a == "--measure-sec") {
      if (!ParseDouble(v, &c->measure_sec) || c->measure_sec <= 0) return false;
    } else if (a == "--drain-ms") {
      if (!ParseInt(v, &c->drain_ms) || c->drain_ms < 0) return false;
    } else if (a == "--socket-buf") {
      if (!ParseInt(v, &c->socket_buf) || c->socket_buf < 16384) return false;
    } else if (a == "--send-threads") {
      if (!ParseInt(v, &c->send_threads) || c->send_threads < 1 || c->send_threads > 32) return false;
    } else if (a == "--recv-threads") {
      if (!ParseInt(v, &c->recv_threads) || c->recv_threads < 1 || c->recv_threads > 32) return false;
    } else if (a == "--register-wave") {
      if (!ParseInt(v, &c->register_wave) || c->register_wave < 1 || c->register_wave > 255) return false;
    } else if (a == "--register-timeout") {
      if (!ParseDouble(v, &c->register_timeout_sec) || c->register_timeout_sec <= 0) return false;
    } else if (a == "--search-retry-ms") {
      if (!ParseDouble(v, &c->search_retry_ms) || c->search_retry_ms < 1) return false;
    } else if (a == "--stop-relay-cpu") {
      if (!ParseDouble(v, &c->stop_relay_cpu) || c->stop_relay_cpu <= 0) return false;
    } else if (a == "--stop-loss") {
      if (!ParseDouble(v, &c->stop_loss) || c->stop_loss <= 0) return false;
    } else if (a == "--stop-p99-ms") {
      if (!ParseDouble(v, &c->stop_p99_ms) || c->stop_p99_ms <= 0) return false;
    } else if (a == "--ready-timeout") {
      if (!ParseDouble(v, &c->ready_timeout_sec) || c->ready_timeout_sec <= 0) return false;
    } else {
      std::fprintf(stderr, "relay_load_tool: unknown argument %s\n", a.c_str());
      return false;
    }
  }
  if (c->relay_port == 0 || c->http_port == 0) return false;
  if (c->admin_key_file.empty() && c->admin_key.empty()) return false;
  if (have_rooms) {
    if (!c->room_schedule.empty()) return false;
    c->room_schedule.push_back(rooms);
  }
  if (c->room_schedule.empty()) c->room_schedule.push_back(1);
  const int need = c->room_schedule.back() * c->room_size;
  if (c->max_peers > 0 && c->max_peers < need) {
    std::fprintf(stderr, "relay_load_tool: schedule needs %d peers, above --max-peers %d\n", need,
                 c->max_peers);
    return false;
  }
  return true;
}

void FillPattern(uint8_t* data, int len) {
  for (int i = 0; i < len; ++i) data[i] = static_cast<uint8_t>(0xA5u ^ (static_cast<unsigned>(i) * 131u));
}

bool SocketSendTo(socket_t s, const void* data, int len, const sockaddr_in& dst) {
  const int n = static_cast<int>(
      sendto(s, reinterpret_cast<const char*>(data), len, 0, reinterpret_cast<const sockaddr*>(&dst),
             sizeof(dst)));
  return n == len;
}

int SocketRecvFrom(socket_t s, void* buf, int len, sockaddr_in* from) {
  socklen_t fl = sizeof(*from);
  return static_cast<int>(recvfrom(s, reinterpret_cast<char*>(buf), len, 0,
                                   reinterpret_cast<sockaddr*>(from), &fl));
}

bool SocketNonblocking(socket_t s) {
#ifdef _WIN32
  u_long on = 1;
  return ioctlsocket(s, FIONBIO, &on) == 0;
#else
  const int flags = fcntl(s, F_GETFL, 0);
  return flags >= 0 && fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

bool HttpGet(uint16_t port, const std::string& path, std::string* body) {
  socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == kInvalidSocket) return false;
#ifdef _WIN32
  DWORD tv = 2000;
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
  timeval tv{2, 0};
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
  sockaddr_in dst{};
  dst.sin_family = AF_INET;
  dst.sin_port = htons(port);
  dst.sin_addr.s_addr = htonl(0x7f000001u);
  if (connect(s, reinterpret_cast<sockaddr*>(&dst), sizeof(dst)) != 0) {
    CloseSocket(s);
    return false;
  }
  const std::string req =
      "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) + "\r\nConnection: close\r\n\r\n";
  size_t sent = 0;
  while (sent < req.size()) {
    const int n = static_cast<int>(send(s, req.data() + sent, static_cast<int>(req.size() - sent), 0));
    if (n <= 0) {
      CloseSocket(s);
      return false;
    }
    sent += static_cast<size_t>(n);
  }
  std::string response;
  char buf[16384];
  for (;;) {
    const int n = static_cast<int>(recv(s, buf, sizeof(buf), 0));
    if (n <= 0) break;
    response.append(buf, static_cast<size_t>(n));
  }
  CloseSocket(s);
  const size_t head_end = response.find("\r\n\r\n");
  if (head_end == std::string::npos || response.find(" 200 ") == std::string::npos) return false;
  *body = response.substr(head_end + 4);
  return true;
}

bool JsonU64(const std::string& json, const char* key, uint64_t* out) {
  const std::string needle = std::string("\"") + key + "\":";
  const size_t at = json.find(needle);
  if (at == std::string::npos) return false;
  size_t p = at + needle.size();
  while (p < json.size() && (json[p] == ' ' || json[p] == '\t')) ++p;
  if (p >= json.size() || json[p] < '0' || json[p] > '9') return false;
  uint64_t value = 0;
  while (p < json.size() && json[p] >= '0' && json[p] <= '9') {
    value = value * 10 + static_cast<uint64_t>(json[p] - '0');
    ++p;
  }
  *out = value;
  return true;
}

bool JsonString(const std::string& json, const char* key, std::string* out) {
  const std::string needle = std::string("\"") + key + "\":\"";
  const size_t at = json.find(needle);
  if (at == std::string::npos) return false;
  size_t p = at + needle.size();
  std::string value;
  while (p < json.size() && json[p] != '"') {
    if (json[p] == '\\' && p + 1 < json.size()) ++p;
    value.push_back(json[p++]);
  }
  if (p >= json.size()) return false;
  *out = value;
  return true;
}

struct RelaySnapshot {
  bool ok = false;
  int pid = 0;
  uint64_t uptime_ms = 0;
  int64_t peers = -1;
  int64_t hosts = -1;
  int64_t active_rooms = -1;
  uint64_t rx = 0;
  uint64_t relayed = 0;
  uint64_t sendfail = 0;
  uint64_t drop_src = 0;
  uint64_t drop_dst = 0;
  uint64_t drop_rate = 0;
  uint64_t bcast_peer_visits = 0;
  uint64_t budget_drop_peer = 0;
  uint64_t budget_drop_discovery = 0;
  uint64_t budget_drop_unanswered = 0;
  std::string search_routing = "unknown";
};

#ifndef _WIN32
struct CpuTimes {
  double cpu_sec = 0.0;
};

bool ReadProcCpu(pid_t pid, bool main_thread, CpuTimes* out) {
  char path[128];
  if (main_thread)
    std::snprintf(path, sizeof(path), "/proc/%d/task/%d/stat", static_cast<int>(pid), static_cast<int>(pid));
  else
    std::snprintf(path, sizeof(path), "/proc/%d/stat", static_cast<int>(pid));
  std::ifstream in(path);
  if (!in) return false;
  std::string line;
  std::getline(in, line);
  const size_t rparen = line.rfind(')');
  if (rparen == std::string::npos) return false;
  std::istringstream rest(line.substr(rparen + 1));
  std::vector<std::string> fields;
  std::string f;
  while (rest >> f) fields.push_back(f);
  // fields[0] = state (field 3); utime = field 14 -> fields[11], stime -> fields[12]
  if (fields.size() < 13) return false;
  const double utime = std::strtod(fields[11].c_str(), nullptr);
  const double stime = std::strtod(fields[12].c_str(), nullptr);
  const long ticks = sysconf(_SC_CLK_TCK);
  if (ticks <= 0) return false;
  out->cpu_sec = (utime + stime) / static_cast<double>(ticks);
  return true;
}

double ToolCpuSec() {
  timespec ts{};
  if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) != 0) return 0.0;
  return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) / 1e9;
}

struct ProcMemory {
  uint64_t rss_bytes = 0;
  uint64_t peak_rss_bytes = 0;
};

ProcMemory ReadProcMemory(const char* path) {
  ProcMemory mem;
  std::ifstream in(path);
  if (!in) return mem;
  std::string key;
  while (in >> key) {
    if (key == "VmRSS:" || key == "VmHWM:") {
      uint64_t kb = 0;
      std::string unit;
      in >> kb >> unit;
      if (key == "VmRSS:")
        mem.rss_bytes = kb * 1024;
      else
        mem.peak_rss_bytes = kb * 1024;
    } else {
      std::string skip;
      std::getline(in, skip);
    }
  }
  return mem;
}

ProcMemory RelayMemory(pid_t pid) {
  char path[128];
  std::snprintf(path, sizeof(path), "/proc/%d/status", static_cast<int>(pid));
  return ReadProcMemory(path);
}

struct UdpSnmp {
  uint64_t in_datagrams = 0;
  uint64_t no_ports = 0;
  uint64_t in_errors = 0;
  uint64_t out_datagrams = 0;
  uint64_t rcvbuf_errors = 0;
  uint64_t sndbuf_errors = 0;
  uint64_t in_csum_errors = 0;
};

UdpSnmp ReadUdpSnmp() {
  UdpSnmp out;
  std::ifstream in("/proc/net/snmp");
  if (!in) return out;
  std::string line;
  std::string header;
  while (std::getline(in, line)) {
    if (line.compare(0, 4, "Udp:") != 0) continue;
    if (header.empty()) {
      header = line;
      continue;
    }
    std::istringstream hs(header);
    std::istringstream vs(line);
    std::string token;
    std::vector<std::string> names;
    std::vector<uint64_t> values;
    while (hs >> token) names.push_back(token);
    while (vs >> token) values.push_back(std::strtoull(token.c_str(), nullptr, 10));
    if (names.size() != values.size()) continue;
    for (size_t i = 1; i < names.size(); ++i) {
      if (names[i] == "InDatagrams") out.in_datagrams = values[i];
      if (names[i] == "NoPorts") out.no_ports = values[i];
      if (names[i] == "InErrors") out.in_errors = values[i];
      if (names[i] == "OutDatagrams") out.out_datagrams = values[i];
      if (names[i] == "RcvbufErrors") out.rcvbuf_errors = values[i];
      if (names[i] == "SndbufErrors") out.sndbuf_errors = values[i];
      if (names[i] == "InCsumErrors") out.in_csum_errors = values[i];
    }
    break;
  }
  return out;
}

uint64_t ReadSocketDrops(const std::vector<uint64_t>& inodes) {
  if (inodes.empty()) return 0;
  std::ifstream in("/proc/net/udp");
  if (!in) return 0;
  std::string line;
  std::getline(in, line);  // header
  uint64_t total = 0;
  while (std::getline(in, line)) {
    std::istringstream ss(line);
    std::string tok;
    std::vector<std::string> fields;
    while (ss >> tok) fields.push_back(tok);
    if (fields.size() < 13) continue;
    const uint64_t inode = std::strtoull(fields[9].c_str(), nullptr, 10);
    if (!std::binary_search(inodes.begin(), inodes.end(), inode)) continue;
    total += std::strtoull(fields[12].c_str(), nullptr, 10);
  }
  return total;
}

struct UdpPortStats {
  uint64_t rx_queue_bytes = 0;
  uint64_t drops = 0;
};

UdpPortStats ReadUdpPortStats(uint16_t port) {
  UdpPortStats out;
  std::ifstream in("/proc/net/udp");
  if (!in) return out;
  std::string line;
  std::getline(in, line);
  const std::string suffix = ":" + [&] {
    char hex[8];
    std::snprintf(hex, sizeof(hex), "%04X", static_cast<unsigned>(port));
    return std::string(hex);
  }();
  while (std::getline(in, line)) {
    std::istringstream ss(line);
    std::string tok;
    std::vector<std::string> fields;
    while (ss >> tok) fields.push_back(tok);
    if (fields.size() < 13) continue;
    if (fields[1].size() < suffix.size() ||
        fields[1].compare(fields[1].size() - suffix.size(), suffix.size(), suffix) != 0)
      continue;
    const size_t colon = fields[4].find(':');
    if (colon == std::string::npos) continue;
    out.rx_queue_bytes = std::strtoull(fields[4].c_str() + colon + 1, nullptr, 16);
    out.drops = std::strtoull(fields[12].c_str(), nullptr, 10);
    return out;
  }
  return out;
}
#else
struct CpuTimes {
  double cpu_sec = 0.0;
};
bool ReadProcCpu(int, bool, CpuTimes* out) {
  out->cpu_sec = 0.0;
  return false;
}
double ToolCpuSec() { return 0.0; }
struct ProcMemory {
  uint64_t rss_bytes = 0;
  uint64_t peak_rss_bytes = 0;
};
ProcMemory RelayMemory(int) { return {}; }
struct UdpSnmp {
  uint64_t in_datagrams = 0, no_ports = 0, in_errors = 0, out_datagrams = 0, rcvbuf_errors = 0,
           sndbuf_errors = 0, in_csum_errors = 0;
};
UdpSnmp ReadUdpSnmp() { return {}; }
uint64_t ReadSocketDrops(const std::vector<uint64_t>&) { return 0; }
struct UdpPortStats {
  uint64_t rx_queue_bytes = 0;
  uint64_t drops = 0;
};
UdpPortStats ReadUdpPortStats(uint16_t) { return {}; }
#endif

struct Peer {
  socket_t sock = kInvalidSocket;
  uint64_t sid = 0;
  std::atomic<uint32_t> vip{0};
  std::atomic<bool> registered{false};
  std::atomic<bool> got_reply{false};
  int room = 0;
  bool host = false;
};

struct SenderState {
  std::atomic<uint64_t> sent_unicast{0};
  std::atomic<uint64_t> sent_broadcast{0};
  std::atomic<uint64_t> sent_search{0};
  std::atomic<uint64_t> send_errors{0};
  std::atomic<uint64_t> pacer_skips{0};
  std::atomic<bool> idle{true};
};

struct ReceiverState {
  std::mutex mu;
  TrafficAccount account;
  uint64_t leak_packets = 0;
  uint64_t search_deliveries_hosts = 0;
  uint64_t search_deliveries_non_hosts = 0;
};

class Engine {
 public:
  explicit Engine(Config cfg) : cfg_(std::move(cfg)) {}
  int Run();

 private:
  bool InitSocketsAndThreads();
  void Shutdown();
  void FillSession(int peer_idx, SessionInfo* s, bool include_vip) const;
  bool SendRegister(int peer_idx);
  bool SendHeartbeat(int peer_idx);
  bool SendControl(int peer_idx, uint32_t dest_vip, uint16_t src_port, uint8_t kind, uint16_t room_id,
                   uint32_t sender_id, uint32_t dest_id, uint32_t epoch, uint32_t seq, int64_t send_ns);
  bool RegisterRange(int from, int to);
  bool FormRooms(int first_room, int last_room);
  void SenderLoop(int tid);
  void ReceiverLoop(int tid);
  void HeartbeatLoop();
  void HandleDatagram(int recv_tid, int peer_idx, const uint8_t* buf, int n,
                      const sockaddr_in& from, std::vector<uint8_t>& ctrl_buf);
  void StartTraffic(uint32_t epoch, int active, int64_t start_ns);
  void StopTraffic();
  void ResetSendState(int active);
  void ResetRecvStats();
  bool FetchSnapshot(RelaySnapshot* out);
  bool WaitFreshSnapshot(RelaySnapshot* out);
  bool FetchStatusJson(std::string* status_body, std::string* state_body);
  bool LoadAdminKey();

  Config cfg_;
  sockaddr_in relay_{};
  int alloc_peers_ = 0;
  int send_threads_ = 1;
  int recv_threads_ = 1;
  std::unique_ptr<Peer[]> peers_;
  RoomLayout layout_;
  std::vector<uint32_t> unicast_seq_;
  std::vector<uint32_t> unicast_cursor_;
  std::vector<uint32_t> bcast_seq_;
  std::vector<uint8_t> searcher_flags_;
  int phase_searchers_ = 0;
  std::vector<uint64_t> socket_inodes_;

  std::vector<std::unique_ptr<SenderState>> sender_states_;
  std::vector<std::unique_ptr<ReceiverState>> recv_states_;
  std::vector<std::thread> sender_threads_;
  std::vector<std::thread> receiver_threads_;
  std::thread heartbeat_thread_;
  std::atomic<bool> stop_{false};

  std::mutex phase_mu_;
  std::condition_variable phase_cv_;
  std::atomic<bool> phase_running_{false};
  bool phase_run_ = false;
  uint32_t phase_epoch_ = 0;
  int phase_active_ = 0;
  int64_t phase_start_ns_ = 0;
  std::atomic<uint32_t> measure_epoch_{0};

  std::atomic<uint64_t> pings_answered_{0};
  std::atomic<uint64_t> search_replies_sent_{0};
  std::atomic<uint64_t> browser_replies_sent_{0};
  std::atomic<uint64_t> heartbeats_sent_{0};
  std::atomic<uint64_t> search_seq_{0};
  std::atomic<uint64_t> search_expected_all_{0};
  std::atomic<uint64_t> search_expected_hosts_{0};
  int phase_hosts_ = 0;
  uint32_t next_epoch_ = 1;
  uint64_t last_uptime_ms_ = 0;
  std::ofstream output_;
};

bool Engine::LoadAdminKey() {
  if (!cfg_.admin_key.empty()) return true;
  std::ifstream in(cfg_.admin_key_file);
  if (!in) return false;
  std::string key;
  std::getline(in, key);
  while (!key.empty() && (key.back() == '\r' || key.back() == '\n' || key.back() == ' ')) key.pop_back();
  if (key.size() != 32) return false;
  cfg_.admin_key = key;
  return true;
}

bool Engine::FetchStatusJson(std::string* status_body, std::string* state_body) {
  if (status_body) {
    status_body->clear();
    if (!HttpGet(cfg_.http_port, "/status", status_body)) return false;
  }
  if (state_body) {
    state_body->clear();
    if (!HttpGet(cfg_.http_port, "/api/state?key=" + cfg_.admin_key, state_body)) return false;
  }
  return true;
}

bool Engine::FetchSnapshot(RelaySnapshot* out) {
  std::string status_body, state_body;
  if (!FetchStatusJson(&status_body, &state_body)) return false;
  RelaySnapshot s;
  s.ok = true;
  uint64_t v = 0;
  if (JsonU64(status_body, "pid", &v)) s.pid = static_cast<int>(v);
  if (JsonU64(status_body, "peers", &v)) s.peers = static_cast<int64_t>(v);
  if (JsonU64(status_body, "hosts", &v)) s.hosts = static_cast<int64_t>(v);
  if (JsonU64(status_body, "active_rooms", &v)) s.active_rooms = static_cast<int64_t>(v);
  if (JsonU64(status_body, "bcast_peer_visits", &v)) {
    s.bcast_peer_visits = v;
  } else if (JsonU64(status_body, "bcast_scans", &v)) {
    s.bcast_peer_visits = v;  // older test relay builds used the old name
  }
  if (JsonU64(status_body, "budget_drop_peer", &v)) s.budget_drop_peer = v;
  if (JsonU64(status_body, "budget_drop_discovery", &v)) s.budget_drop_discovery = v;
  if (JsonU64(status_body, "budget_drop_unanswered", &v)) s.budget_drop_unanswered = v;
  JsonString(status_body, "search_routing", &s.search_routing);
  if (JsonU64(state_body, "uptime_ms", &v)) s.uptime_ms = v;
  if (JsonU64(state_body, "peers", &v)) s.peers = static_cast<int64_t>(v);
  if (JsonU64(state_body, "hosts", &v)) s.hosts = static_cast<int64_t>(v);
  if (JsonU64(state_body, "hosts_active", &v)) s.active_rooms = static_cast<int64_t>(v);
  if (JsonU64(state_body, "rx", &v)) s.rx = v;
  if (JsonU64(state_body, "relayed", &v)) s.relayed = v;
  if (JsonU64(state_body, "sendfail", &v)) s.sendfail = v;
  if (JsonU64(state_body, "drop_src", &v)) s.drop_src = v;
  if (JsonU64(state_body, "drop_dst", &v)) s.drop_dst = v;
  if (JsonU64(state_body, "drop_rate", &v)) s.drop_rate = v;
  *out = s;
  return true;
}

bool Engine::WaitFreshSnapshot(RelaySnapshot* out) {
  // The detailed /api/state document is published every 500 ms. Fetch it
  // once after traffic stopped, then wait for the next publication: that
  // snapshot was built while traffic was off, so its counters are final.
  RelaySnapshot first;
  const int64_t deadline = NowNs() + 5'000'000'000LL;
  bool any_fetch = false;
  while (NowNs() < deadline) {
    if (FetchSnapshot(&first)) {
      any_fetch = true;
      break;
    }
    SleepMs(20);
  }
  if (!any_fetch) {
    std::fprintf(stderr, "relay_load_tool: snapshot HTTP fetch failed\n");
    return false;
  }
  const uint64_t seen = first.uptime_ms;
  while (NowNs() < deadline) {
    RelaySnapshot next;
    if (FetchSnapshot(&next) && next.uptime_ms > seen) {
      *out = next;
      last_uptime_ms_ = next.uptime_ms;
      return true;
    }
    SleepMs(25);
  }
  std::fprintf(stderr, "relay_load_tool: snapshot uptime did not advance (seen %llu last %llu)\n",
               static_cast<unsigned long long>(seen), static_cast<unsigned long long>(last_uptime_ms_));
  return false;
}

void Engine::FillSession(int peer_idx, SessionInfo* s, bool include_vip) const {
  std::memset(s, 0, sizeof(*s));
  const Peer& p = peers_[peer_idx];
  s->session_id = p.sid;
  s->props[s->prop_count++] = {kOnlineVersionPropId, 2};
  s->virtual_ip = include_vip ? p.vip.load(std::memory_order_relaxed) : 0;
  s->gamemode = 1;
  s->map = 1;
  s->max_players = static_cast<uint8_t>(cfg_.room_size);
  s->cur_players = static_cast<uint8_t>(cfg_.room_size);
  s->is_host = p.host ? 1 : 0;
  std::snprintf(s->name, sizeof(s->name), "Load Room %d", p.room);
  std::snprintf(s->gamertag, sizeof(s->gamertag), "Load%05d", peer_idx);
}

bool Engine::SendRegister(int peer_idx) {
  RegisterMsg m{};
  m.hdr.magic = kMagic;
  m.hdr.version = kProtocolVersion;
  m.hdr.type = static_cast<uint8_t>(MsgType::kRegister);
  FillSession(peer_idx, &m.session, false);
  return SocketSendTo(peers_[peer_idx].sock, &m, static_cast<int>(sizeof(m)), relay_);
}

bool Engine::SendHeartbeat(int peer_idx) {
  RegisterMsg m{};
  m.hdr.magic = kMagic;
  m.hdr.version = kProtocolVersion;
  m.hdr.type = static_cast<uint8_t>(MsgType::kHeartbeat);
  FillSession(peer_idx, &m.session, true);
  return SocketSendTo(peers_[peer_idx].sock, &m, static_cast<int>(sizeof(m)), relay_);
}

bool Engine::SendControl(int peer_idx, uint32_t dest_vip, uint16_t src_port, uint8_t kind,
                         uint16_t room_id, uint32_t sender_id, uint32_t dest_id, uint32_t epoch,
                         uint32_t seq, int64_t send_ns) {
  uint8_t out[sizeof(RelayMsg) + kMaxInner];
  FillPattern(out + sizeof(RelayMsg), cfg_.payload_size);
  auto* rm = reinterpret_cast<RelayMsg*>(out);
  rm->hdr.magic = kMagic;
  rm->hdr.version = kProtocolVersion;
  rm->hdr.type = static_cast<uint8_t>(MsgType::kRelay);
  rm->addr = dest_vip;
  rm->src_port = src_port;
  rm->inner_len = static_cast<uint16_t>(cfg_.payload_size);
  PacketHeader ph{};
  ph.magic = kLoadMagic;
  ph.version = kLoadVersion;
  ph.kind = kind;
  ph.room_id = room_id;
  ph.sender_id = sender_id;
  ph.dest_id = dest_id;
  ph.epoch = epoch;
  ph.seq = seq;
  ph.send_ns = static_cast<uint64_t>(send_ns);
  std::memcpy(out + sizeof(RelayMsg), &ph, sizeof(ph));
  return SocketSendTo(peers_[peer_idx].sock, out,
                      static_cast<int>(sizeof(RelayMsg)) + cfg_.payload_size, relay_);
}

bool Engine::InitSocketsAndThreads() {
  if (!LoadAdminKey()) {
    std::fprintf(stderr, "relay_load_tool: cannot read admin key (need 32 hex chars)\n");
    return false;
  }
#ifndef _WIN32
  {
    rlimit rl{};
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0) {
      const rlim_t want = static_cast<rlim_t>(alloc_peers_ + 2048);
      if (rl.rlim_cur < want) {
        rl.rlim_cur = std::min(want, rl.rlim_max);
        setrlimit(RLIMIT_NOFILE, &rl);
      }
    }
  }
#endif
  relay_ = {};
  relay_.sin_family = AF_INET;
  relay_.sin_port = htons(cfg_.relay_port);
  relay_.sin_addr.s_addr = htonl(0x7f000001u);

  send_threads_ = std::min(cfg_.send_threads, std::max(1, alloc_peers_));
  recv_threads_ = std::min(cfg_.recv_threads, std::max(1, alloc_peers_));
  peers_ = std::make_unique<Peer[]>(alloc_peers_);
  unicast_seq_.assign(static_cast<size_t>(alloc_peers_) * cfg_.room_size, 0);
  unicast_cursor_.assign(alloc_peers_, 0);
  bcast_seq_.assign(alloc_peers_, 0);
  searcher_flags_.assign(alloc_peers_, 0);

  uint64_t sid_base = static_cast<uint64_t>(NowNs()) & 0x0000FFFFFFFFFFFFull;
  if (sid_base == 0) sid_base = 0x51A7ull;
  layout_ = RoomLayout(cfg_.room_size, alloc_peers_);
  for (int i = 0; i < alloc_peers_; ++i) {
    Peer& p = peers_[i];
    p.room = layout_.room_of(i);
    p.host = layout_.is_host(i);
    p.sid = (0x4C4F414400000000ull) | ((sid_base + static_cast<uint64_t>(i) + 1) & 0x00000000FFFFFFFFull);
    p.sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (p.sock == kInvalidSocket) {
      std::fprintf(stderr, "relay_load_tool: socket failed at peer %d: %d\n", i, LastSocketError());
      return false;
    }
    int buf = cfg_.socket_buf;
    setsockopt(p.sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buf), sizeof(buf));
    setsockopt(p.sock, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&buf), sizeof(buf));
    SocketNonblocking(p.sock);
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = 0;
    local.sin_addr.s_addr = htonl(0x7f000001u);
    if (bind(p.sock, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
      std::fprintf(stderr, "relay_load_tool: bind failed at peer %d: %d\n", i, LastSocketError());
      return false;
    }
#ifndef _WIN32
    struct stat st{};
    if (fstat(p.sock, &st) == 0) socket_inodes_.push_back(static_cast<uint64_t>(st.st_ino));
#endif
  }
  std::sort(socket_inodes_.begin(), socket_inodes_.end());
  for (int t = 0; t < send_threads_; ++t) {
    auto st = std::make_unique<SenderState>();
    sender_states_.push_back(std::move(st));
  }
  for (int t = 0; t < recv_threads_; ++t) {
    recv_states_.push_back(std::make_unique<ReceiverState>());
  }
  for (int t = 0; t < recv_threads_; ++t)
    receiver_threads_.emplace_back([this, t] { ReceiverLoop(t); });
  for (int t = 0; t < send_threads_; ++t)
    sender_threads_.emplace_back([this, t] { SenderLoop(t); });
  heartbeat_thread_ = std::thread([this] { HeartbeatLoop(); });
  return true;
}

void Engine::Shutdown() {
  stop_.store(true, std::memory_order_release);
  phase_running_.store(false, std::memory_order_release);
  {
    std::lock_guard<std::mutex> lk(phase_mu_);
    phase_run_ = false;
  }
  phase_cv_.notify_all();
  if (heartbeat_thread_.joinable()) heartbeat_thread_.join();
  for (auto& t : sender_threads_)
    if (t.joinable()) t.join();
  for (auto& t : receiver_threads_)
    if (t.joinable()) t.join();
  for (int i = 0; i < alloc_peers_; ++i) {
    Peer& p = peers_[i];
    if (p.sock != kInvalidSocket) {
      CloseSocket(p.sock);
      p.sock = kInvalidSocket;
    }
  }
}

void Engine::HeartbeatLoop() {
  while (!stop_.load(std::memory_order_acquire)) {
    for (int i = 0; i < alloc_peers_ && !stop_.load(std::memory_order_acquire); ++i) {
      if (peers_[i].registered.load(std::memory_order_acquire)) {
        if (SendHeartbeat(i)) heartbeats_sent_.fetch_add(1, std::memory_order_relaxed);
      }
    }
    for (int i = 0; i < 40 && !stop_.load(std::memory_order_acquire); ++i) SleepMs(100);
  }
}

bool Engine::RegisterRange(int from, int to) {
  int wave_retries = 0;
  int cur = from;
  while (cur < to) {
    const int wave_end = std::min(to, cur + cfg_.register_wave);
    for (int i = cur; i < wave_end; ++i) peers_[i].registered.store(false, std::memory_order_release);
    for (int i = cur; i < wave_end; ++i) SendRegister(i);
    const int64_t deadline = NowNs() + static_cast<int64_t>(cfg_.register_timeout_sec * 1e9);
    int64_t next_retry = NowNs() + 500'000'000LL;
    for (;;) {
      bool all = true;
      for (int i = cur; i < wave_end; ++i)
        if (!peers_[i].registered.load(std::memory_order_acquire)) {
          all = false;
          break;
        }
      if (all) break;
      if (NowNs() >= deadline) {
        std::fprintf(stderr,
                     "relay_load_tool: registration timeout at peers %d..%d (relay cap or lost packets)\n",
                     cur, wave_end - 1);
        return false;
      }
      if (NowNs() >= next_retry) {
        ++wave_retries;
        for (int i = cur; i < wave_end; ++i)
          if (!peers_[i].registered.load(std::memory_order_acquire)) SendRegister(i);
        next_retry = NowNs() + 500'000'000LL;
      }
      SleepMs(3);
    }
    cur = wave_end;
  }
  if (wave_retries)
    std::fprintf(stderr, "relay_load_tool: registration retried %d time(s)\n", wave_retries);
  return true;
}

bool Engine::FormRooms(int first_room, int last_room) {
  const int64_t retry_ns = static_cast<int64_t>(cfg_.search_retry_ms * 1e6);
  // Rooms form one at a time: a step that adds many rooms must not throw
  // thousands of simultaneous discovery broadcasts at the relay before the
  // measurement even starts.
  for (int r = first_room; r < last_room; ++r) {
    const int host = layout_.host_of(r);
    int remaining = cfg_.room_size - 1;
    for (int slot = 1; slot < cfg_.room_size; ++slot) {
      peers_[host + slot].got_reply.store(false, std::memory_order_release);
    }
    const int64_t room_deadline = NowNs() + 10'000'000'000LL;
    int64_t next_retry = NowNs();
    bool first = true;
    while (remaining > 0) {
      const int64_t now = NowNs();
      if (now >= room_deadline) {
        std::fprintf(stderr, "relay_load_tool: LAN search reply timeout in room %d with %d joiner(s) left\n",
                     r, remaining);
        return false;
      }
      if (first || now >= next_retry) {
        first = false;
        for (int slot = 1; slot < cfg_.room_size; ++slot) {
          const int p = layout_.member_of(r, slot);
          if (peers_[p].got_reply.load(std::memory_order_acquire)) continue;
          const uint32_t seq = static_cast<uint32_t>(search_seq_.fetch_add(1, std::memory_order_relaxed));
          SendControl(p, 0, kDiscoveryPort, kSearch, static_cast<uint16_t>(r),
                      static_cast<uint32_t>(p), 0xFFFFFFFFu, 0, seq, NowNs());
        }
        next_retry = now + retry_ns;
      }
      remaining = 0;
      for (int slot = 1; slot < cfg_.room_size; ++slot) {
        if (!peers_[layout_.member_of(r, slot)].got_reply.load(std::memory_order_acquire)) ++remaining;
      }
      if (remaining > 0) SleepMs(2);
    }
    // A real game follows the LAN answer with game-port traffic in both
    // directions; the relay only links a pair once both directions exist.
    const uint32_t host_vip = peers_[host].vip.load(std::memory_order_acquire);
    for (int slot = 1; slot < cfg_.room_size; ++slot) {
      const int joiner = layout_.member_of(r, slot);
      const uint32_t joiner_vip = peers_[joiner].vip.load(std::memory_order_acquire);
      const uint32_t seq = static_cast<uint32_t>(search_seq_.fetch_add(1, std::memory_order_relaxed));
      SendControl(joiner, host_vip, cfg_.game_port, kForm, static_cast<uint16_t>(r),
                  static_cast<uint32_t>(joiner), static_cast<uint32_t>(host), 0, seq, NowNs());
      SendControl(host, joiner_vip, cfg_.game_port, kForm, static_cast<uint16_t>(r),
                  static_cast<uint32_t>(host), static_cast<uint32_t>(joiner), 0, seq, NowNs());
    }
  }
  SleepMs(300);
  return true;
}

void Engine::ResetSendState(int active) {
  for (int p = 0; p < active; ++p) {
    unicast_cursor_[p] = 0;
    bcast_seq_[p] = 0;
    for (int d = 0; d < cfg_.room_size; ++d)
      unicast_seq_[static_cast<size_t>(p) * cfg_.room_size + d] = 0;
  }
}

void Engine::StartTraffic(uint32_t epoch, int active, int64_t start_ns) {
  const int k = (cfg_.search_rate > 0 && cfg_.search_share > 0 && active > 0)
                    ? std::max(1, static_cast<int>(std::llround(static_cast<double>(active) * cfg_.search_share)))
                    : 0;
  phase_searchers_ = std::min(k, active);
  std::fill(searcher_flags_.begin(), searcher_flags_.end(), 0);
  phase_hosts_ = 0;
  for (int p = 0; p < active; ++p)
    if (peers_[p].host) ++phase_hosts_;
  search_expected_all_.store(0, std::memory_order_relaxed);
  search_expected_hosts_.store(0, std::memory_order_relaxed);
  for (int j = 0; j < phase_searchers_; ++j) {
    int idx = static_cast<int>((static_cast<double>(j) + 0.5) * active / std::max(1, phase_searchers_));
    if (idx >= active) idx = active - 1;
    searcher_flags_[idx] = 1;
  }
  for (int t = 0; t < send_threads_; ++t) {
    SenderState& st = *sender_states_[t];
    st.sent_unicast.store(0, std::memory_order_relaxed);
    st.sent_broadcast.store(0, std::memory_order_relaxed);
    st.sent_search.store(0, std::memory_order_relaxed);
    st.send_errors.store(0, std::memory_order_relaxed);
    st.pacer_skips.store(0, std::memory_order_relaxed);
    st.idle.store(false, std::memory_order_release);
  }
  phase_running_.store(true, std::memory_order_release);
  {
    std::lock_guard<std::mutex> lk(phase_mu_);
    phase_epoch_ = epoch;
    phase_active_ = active;
    phase_start_ns_ = start_ns;
    phase_run_ = true;
  }
  phase_cv_.notify_all();
}

void Engine::StopTraffic() {
  phase_running_.store(false, std::memory_order_release);
  {
    std::lock_guard<std::mutex> lk(phase_mu_);
    phase_run_ = false;
  }
  const int64_t deadline = NowNs() + 5'000'000'000LL;
  for (int t = 0; t < send_threads_; ++t) {
    while (!sender_states_[t]->idle.load(std::memory_order_acquire)) {
      if (NowNs() > deadline) {
        std::fprintf(stderr, "relay_load_tool: sender thread %d did not stop\n", t);
        return;
      }
      SleepMs(1);
    }
  }
}

void Engine::ResetRecvStats() {
  measure_epoch_.store(0, std::memory_order_release);
  for (int t = 0; t < recv_threads_; ++t) {
    ReceiverState& rs = *recv_states_[t];
    std::lock_guard<std::mutex> lk(rs.mu);
    rs.account.Reset(0);
    rs.leak_packets = 0;
    rs.search_deliveries_hosts = 0;
    rs.search_deliveries_non_hosts = 0;
  }
}

void Engine::SenderLoop(int tid) {
  SenderState& st = *sender_states_[tid];
  std::vector<int> mine;
  for (int p = tid; p < alloc_peers_; p += send_threads_) mine.push_back(p);
  std::vector<Pacer> u_pacers(mine.size()), b_pacers(mine.size()), s_pacers(mine.size());
  std::vector<uint8_t> tx(static_cast<size_t>(sizeof(RelayMsg)) + cfg_.payload_size);
  FillPattern(tx.data() + sizeof(RelayMsg), cfg_.payload_size);
  // Burst: every period one packet goes to each other member back to back,
  // like a game that sends its state to the whole room in one tick.
  const double u_rate = cfg_.burst ? cfg_.unicast_pps : cfg_.unicast_pps * std::max(0, cfg_.room_size - 1);
  const int64_t u_period = u_rate > 0 ? static_cast<int64_t>(std::llround(1e9 / u_rate)) : 0;
  const int64_t b_period = cfg_.broadcast_pps > 0 ? static_cast<int64_t>(std::llround(1e9 / cfg_.broadcast_pps)) : 0;
  const int64_t s_period = cfg_.search_rate > 0 ? static_cast<int64_t>(std::llround(1e9 / cfg_.search_rate)) : 0;
  constexpr int64_t kMaxLagNs = 50'000'000;
  for (;;) {
    uint32_t epoch = 0;
    int active = 0;
    int64_t start_ns = 0;
    {
      std::unique_lock<std::mutex> lk(phase_mu_);
      phase_cv_.wait(lk, [&] { return phase_run_ || stop_.load(std::memory_order_acquire); });
      if (stop_.load(std::memory_order_acquire)) break;
      epoch = phase_epoch_;
      active = phase_active_;
      start_ns = phase_start_ns_;
    }
    for (size_t i = 0; i < mine.size(); ++i) {
      const int p = mine[i];
      const double phase = cfg_.burst_sync
          ? 0.0
          : static_cast<double>((static_cast<uint64_t>(p) * 2654435761ull) % 1000) / 1000.0;
      u_pacers[i].Reset(start_ns + static_cast<int64_t>(phase * static_cast<double>(u_period)), u_period);
      b_pacers[i].Reset(start_ns + static_cast<int64_t>(phase * static_cast<double>(b_period)), b_period);
      s_pacers[i].Reset(start_ns + static_cast<int64_t>(phase * static_cast<double>(s_period)), s_period);
    }
    uint8_t* inner = tx.data() + sizeof(RelayMsg);
    auto* rm = reinterpret_cast<RelayMsg*>(tx.data());
    rm->hdr.magic = kMagic;
    rm->hdr.version = kProtocolVersion;
    rm->hdr.type = static_cast<uint8_t>(MsgType::kRelay);
    rm->inner_len = static_cast<uint16_t>(cfg_.payload_size);
    PacketHeader ph{};
    ph.magic = kLoadMagic;
    ph.version = kLoadVersion;
    ph.epoch = epoch;
    while (phase_running_.load(std::memory_order_acquire) && !stop_.load(std::memory_order_acquire)) {
      const int64_t now = NowNs();
      int64_t next_wake = now + 10'000'000;
      bool did_work = false;
      for (size_t i = 0; i < mine.size(); ++i) {
        const int p = mine[i];
        if (p >= active) continue;
        const int room = peers_[p].room;
        const int local_pos = layout_.slot_of(p);
        if (u_pacers[i].Valid()) {
          if (u_pacers[i].Due(now)) {
            did_work = true;
            const int sends = cfg_.burst ? cfg_.room_size - 1 : 1;
            for (int k = 0; k < sends; ++k) {
              uint32_t slot = unicast_cursor_[p]++;
              if (static_cast<int>(slot) >= cfg_.room_size - 1) {
                slot = 0;
                unicast_cursor_[p] = 1;
              }
              const int dest_pos = (local_pos + 1 + static_cast<int>(slot)) % cfg_.room_size;
              const int dest = layout_.member_of(room, dest_pos);
              const uint32_t dest_vip = peers_[dest].vip.load(std::memory_order_relaxed);
              uint32_t& seq = unicast_seq_[static_cast<size_t>(p) * cfg_.room_size + slot];
              ph.kind = kUnicast;
              ph.room_id = static_cast<uint16_t>(room);
              ph.sender_id = static_cast<uint32_t>(p);
              ph.dest_id = static_cast<uint32_t>(dest);
              ph.seq = seq;
              ph.send_ns = static_cast<uint64_t>(NowNs());
              rm->addr = dest_vip;
              rm->src_port = cfg_.game_port;
              std::memcpy(inner, &ph, sizeof(ph));
              if (SocketSendTo(peers_[p].sock, tx.data(),
                               static_cast<int>(sizeof(RelayMsg)) + cfg_.payload_size, relay_)) {
                ++seq;
                st.sent_unicast.fetch_add(1, std::memory_order_relaxed);
              } else {
                st.send_errors.fetch_add(1, std::memory_order_relaxed);
              }
            }
            const uint64_t missed = u_pacers[i].Advance(now, kMaxLagNs);
            if (missed) st.pacer_skips.fetch_add(missed, std::memory_order_relaxed);
          }
          next_wake = std::min(next_wake, u_pacers[i].next_ns());
        }
        if (b_pacers[i].Valid()) {
          if (b_pacers[i].Due(now)) {
            did_work = true;
            uint32_t& seq = bcast_seq_[p];
            ph.kind = kBroadcast;
            ph.room_id = static_cast<uint16_t>(room);
            ph.sender_id = static_cast<uint32_t>(p);
            ph.dest_id = 0xFFFFFFFFu;
            ph.seq = seq;
            ph.send_ns = static_cast<uint64_t>(NowNs());
            rm->addr = 0;
            rm->src_port = cfg_.game_port;
            std::memcpy(inner, &ph, sizeof(ph));
            if (SocketSendTo(peers_[p].sock, tx.data(),
                             static_cast<int>(sizeof(RelayMsg)) + cfg_.payload_size, relay_)) {
              ++seq;
              st.sent_broadcast.fetch_add(1, std::memory_order_relaxed);
            } else {
              st.send_errors.fetch_add(1, std::memory_order_relaxed);
            }
            const uint64_t missed = b_pacers[i].Advance(now, kMaxLagNs);
            if (missed) st.pacer_skips.fetch_add(missed, std::memory_order_relaxed);
          }
          next_wake = std::min(next_wake, b_pacers[i].next_ns());
        }
        if (s_pacers[i].Valid() && searcher_flags_[p]) {
          if (s_pacers[i].Due(now)) {
            did_work = true;
            ph.kind = kBrowserSearch;
            ph.room_id = static_cast<uint16_t>(room);
            ph.sender_id = static_cast<uint32_t>(p);
            ph.dest_id = 0xFFFFFFFFu;
            ph.seq = static_cast<uint32_t>(search_seq_.fetch_add(1, std::memory_order_relaxed));
            ph.send_ns = static_cast<uint64_t>(NowNs());
            rm->addr = 0;
            rm->src_port = kDiscoveryPort;
            std::memcpy(inner, &ph, sizeof(ph));
            if (SocketSendTo(peers_[p].sock, tx.data(),
                             static_cast<int>(sizeof(RelayMsg)) + cfg_.payload_size, relay_)) {
              st.sent_search.fetch_add(1, std::memory_order_relaxed);
              const uint64_t all_targets = active > 0 ? static_cast<uint64_t>(active - 1) : 0;
              const uint64_t host_targets = static_cast<uint64_t>(
                  std::max(0, phase_hosts_ - (peers_[p].host ? 1 : 0)));
              search_expected_all_.fetch_add(all_targets, std::memory_order_relaxed);
              search_expected_hosts_.fetch_add(host_targets, std::memory_order_relaxed);
            } else {
              st.send_errors.fetch_add(1, std::memory_order_relaxed);
            }
            const uint64_t missed = s_pacers[i].Advance(now, kMaxLagNs);
            if (missed) st.pacer_skips.fetch_add(missed, std::memory_order_relaxed);
          }
          next_wake = std::min(next_wake, s_pacers[i].next_ns());
        }
      }
      if (!did_work && next_wake > now) {
        const int64_t wait = std::min<int64_t>(next_wake - now, 5'000'000);
        if (wait > 1000) std::this_thread::sleep_for(std::chrono::nanoseconds(wait));
      }
    }
    st.idle.store(true, std::memory_order_release);
    phase_cv_.notify_all();
  }
}

void Engine::HandleDatagram(int recv_tid, int peer_idx, const uint8_t* buf, int n,
                            const sockaddr_in& from, std::vector<uint8_t>& ctrl_buf) {
  if (n < static_cast<int>(sizeof(MsgHeader))) return;
  const auto* h = reinterpret_cast<const MsgHeader*>(buf);
  if (h->magic != kMagic || h->version != kProtocolVersion) return;
  if (h->type == static_cast<uint8_t>(MsgType::kPing) && n >= static_cast<int>(sizeof(PingMsg))) {
    const auto* pm = reinterpret_cast<const PingMsg*>(buf);
    PingMsg pong{};
    pong.hdr.magic = kMagic;
    pong.hdr.version = kProtocolVersion;
    pong.hdr.type = static_cast<uint8_t>(MsgType::kPong);
    pong.token = pm->token;
    SocketSendTo(peers_[peer_idx].sock, &pong, static_cast<int>(sizeof(pong)), from);
    pings_answered_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  Peer& self = peers_[peer_idx];
  if (h->type == static_cast<uint8_t>(MsgType::kRegisterAck) &&
      n >= static_cast<int>(sizeof(RegisterMsg))) {
    const auto* rm = reinterpret_cast<const RegisterMsg*>(buf);
    self.vip.store(rm->session.virtual_ip, std::memory_order_release);
    self.registered.store(true, std::memory_order_release);
    return;
  }
  if (h->type != static_cast<uint8_t>(MsgType::kRelayDeliver) || n < static_cast<int>(sizeof(RelayMsg)))
    return;
  const auto* rm = reinterpret_cast<const RelayMsg*>(buf);
  if (rm->inner_len > kMaxInner || n < static_cast<int>(sizeof(RelayMsg)) + static_cast<int>(rm->inner_len))
    return;
  if (rm->inner_len < sizeof(PacketHeader)) return;
  PacketHeader ph{};
  std::memcpy(&ph, buf + sizeof(RelayMsg), sizeof(ph));
  if (ph.magic != kLoadMagic || ph.version != kLoadVersion) return;
  auto* out = ctrl_buf.data();
  auto* orm = reinterpret_cast<RelayMsg*>(out);
  auto fill_reply = [&](uint32_t dest_vip, uint16_t src_port, uint8_t kind, uint32_t seq) {
    orm->hdr.magic = kMagic;
    orm->hdr.version = kProtocolVersion;
    orm->hdr.type = static_cast<uint8_t>(MsgType::kRelay);
    orm->addr = dest_vip;
    orm->src_port = src_port;
    orm->inner_len = static_cast<uint16_t>(cfg_.payload_size);
    PacketHeader reply = ph;
    reply.kind = kind;
    reply.room_id = static_cast<uint16_t>(self.room);
    reply.sender_id = static_cast<uint32_t>(peer_idx);
    reply.dest_id = ph.sender_id;
    reply.epoch = 0;
    reply.seq = seq;
    reply.send_ns = static_cast<uint64_t>(NowNs());
    std::memcpy(out + sizeof(RelayMsg), &reply, sizeof(reply));
    return SocketSendTo(self.sock, out, static_cast<int>(sizeof(RelayMsg)) + cfg_.payload_size, relay_);
  };
  switch (ph.kind) {
    case kSearch:
      if (self.host && ph.room_id == static_cast<uint16_t>(self.room)) {
        if (fill_reply(rm->addr, kDiscoveryPort, kSearchReply, ph.seq))
          search_replies_sent_.fetch_add(1, std::memory_order_relaxed);
      }
      break;
    case kBrowserSearch:
      // Ongoing browser searches measure the discovery fan-out. Formation
      // searches (kSearch, above) get their own host's reply; answering every
      // browser search from a host in another room would put that pair in
      // lan_reach and let its in-room broadcasts cross rooms for 30 s.
      {
        const uint32_t epoch = measure_epoch_.load(std::memory_order_acquire);
        if (epoch != 0 && ph.epoch == epoch) {
          ReceiverState& rs = *recv_states_[recv_tid];
          std::lock_guard<std::mutex> lk(rs.mu);
          if (self.host)
            ++rs.search_deliveries_hosts;
          else
            ++rs.search_deliveries_non_hosts;
        }
      }
      break;
    case kSearchReply:
      if (!self.host && ph.room_id == static_cast<uint16_t>(self.room) &&
          ph.sender_id == static_cast<uint32_t>(layout_.host_of(self.room)))
        self.got_reply.store(true, std::memory_order_release);
      break;
    case kUnicast:
    case kBroadcast: {
      const uint32_t epoch = measure_epoch_.load(std::memory_order_acquire);
      if (epoch == 0 || ph.epoch != epoch) break;
      const uint64_t recv_ns = static_cast<uint64_t>(NowNs());
      ReceiverState& rs = *recv_states_[recv_tid];
      std::lock_guard<std::mutex> lk(rs.mu);
      if (ph.room_id != static_cast<uint16_t>(self.room)) {
        ++rs.leak_packets;
        break;
      }
      const uint64_t key = (static_cast<uint64_t>(peer_idx) << 32) |
                           (static_cast<uint64_t>(ph.sender_id) << 8) |
                           (ph.kind == kBroadcast ? 2ull : 1ull);
      rs.account.OnReceive(key, ph.seq, ph.send_ns, recv_ns);
      break;
    }
    default:
      break;
  }
}

void Engine::ReceiverLoop(int tid) {
  ReceiverState& rs = *recv_states_[tid];
  (void)rs;
  std::vector<uint8_t> ctrl_buf(static_cast<size_t>(sizeof(RelayMsg)) + cfg_.payload_size);
  FillPattern(ctrl_buf.data() + sizeof(RelayMsg), cfg_.payload_size);
  auto* orm = reinterpret_cast<RelayMsg*>(ctrl_buf.data());
  orm->hdr.magic = kMagic;
  orm->hdr.version = kProtocolVersion;
  orm->hdr.type = static_cast<uint8_t>(MsgType::kRelay);
  orm->inner_len = static_cast<uint16_t>(cfg_.payload_size);
#if defined(__linux__)
  const int ep = epoll_create1(0);
  if (ep >= 0) {
    for (int p = tid; p < alloc_peers_; p += recv_threads_) {
      epoll_event ev{};
      ev.events = EPOLLIN;
      ev.data.u32 = static_cast<uint32_t>(p);
      epoll_ctl(ep, EPOLL_CTL_ADD, peers_[p].sock, &ev);
    }
    constexpr int kBatch = 32;
    constexpr int kMaxDatagram = 2048;
    std::vector<uint8_t> mbuf(static_cast<size_t>(kBatch) * kMaxDatagram);
    std::array<struct mmsghdr, kBatch> msgs{};
    std::array<struct iovec, kBatch> iovs{};
    std::array<sockaddr_in, kBatch> froms{};
    epoll_event events[64];
    while (!stop_.load(std::memory_order_acquire)) {
      const int nfds = epoll_wait(ep, events, 64, 20);
      for (int e = 0; e < nfds; ++e) {
        const int p = static_cast<int>(events[e].data.u32);
        for (;;) {
          for (int j = 0; j < kBatch; ++j) {
            std::memset(&froms[j], 0, sizeof(sockaddr_in));
            iovs[j].iov_base = &mbuf[static_cast<size_t>(j) * kMaxDatagram];
            iovs[j].iov_len = kMaxDatagram;
            std::memset(&msgs[j], 0, sizeof(msgs[j]));
            msgs[j].msg_hdr.msg_name = &froms[j];
            msgs[j].msg_hdr.msg_namelen = sizeof(sockaddr_in);
            msgs[j].msg_hdr.msg_iov = &iovs[j];
            msgs[j].msg_hdr.msg_iovlen = 1;
          }
          const int got = recvmmsg(peers_[p].sock, msgs.data(), kBatch, MSG_DONTWAIT, nullptr);
          if (got <= 0) break;
          for (int j = 0; j < got; ++j) {
            HandleDatagram(tid, p, &mbuf[static_cast<size_t>(j) * kMaxDatagram],
                           static_cast<int>(msgs[j].msg_len), froms[j], ctrl_buf);
          }
          if (got < kBatch) break;
        }
      }
    }
    CloseSocket(ep);
    return;
  }
#endif
  // Fallback (Windows): poll each assigned socket.
  uint8_t buf[2048];
  while (!stop_.load(std::memory_order_acquire)) {
    bool got_any = false;
    for (int p = tid; p < alloc_peers_; p += recv_threads_) {
      for (;;) {
        sockaddr_in from{};
        const int n = SocketRecvFrom(peers_[p].sock, buf, sizeof(buf), &from);
        if (n <= 0) {
          if (n < 0 && !SocketWouldBlock(LastSocketError())) {}
          break;
        }
        got_any = true;
        HandleDatagram(tid, p, buf, n, from, ctrl_buf);
      }
    }
    if (!got_any) SleepMs(1);
  }
}

int Engine::Run() {
  int max_rooms = cfg_.room_schedule.back();
  int max_need = max_rooms * cfg_.room_size;
  alloc_peers_ = cfg_.max_peers > 0 ? cfg_.max_peers : max_need;
  if (cfg_.max_peers > 0 && alloc_peers_ < max_need) {
    std::fprintf(stderr, "relay_load_tool: --max-peers below schedule size\n");
    return 2;
  }
  if (!cfg_.output_file.empty()) {
    output_.open(cfg_.output_file, std::ios::binary | std::ios::trunc);
    if (!output_) {
      std::fprintf(stderr, "relay_load_tool: cannot open output %s\n", cfg_.output_file.c_str());
      return 2;
    }
  }
  if (!InitSocketsAndThreads()) {
    Shutdown();
    return 2;
  }
  // Wait for the relay HTTP endpoint and get its pid.
  RelaySnapshot first;
  const int64_t ready_deadline = NowNs() + static_cast<int64_t>(cfg_.ready_timeout_sec * 1e9);
  bool ready = false;
  while (NowNs() < ready_deadline) {
    if (FetchSnapshot(&first)) {
      ready = true;
      break;
    }
    SleepMs(50);
  }
  if (!ready) {
    std::fprintf(stderr, "relay_load_tool: relay HTTP /status or /api/state not reachable\n");
    Shutdown();
    return 2;
  }
  if (cfg_.relay_pid <= 0) cfg_.relay_pid = first.pid;
  last_uptime_ms_ = first.uptime_ms;
  if (!WaitFreshSnapshot(&first)) {
    std::fprintf(stderr, "relay_load_tool: relay state did not advance\n");
    Shutdown();
    return 2;
  }

  int active = 0;
  int done_rooms = 0;
  int step = 0;
  std::vector<int> schedule = cfg_.room_schedule;
  for (size_t si = 0; si < schedule.size(); ++si) {
    const int target_rooms = schedule[si];
    const int target_peers = target_rooms * cfg_.room_size;
    if (!RegisterRange(active, target_peers)) {
      Shutdown();
      return 3;
    }
    if (!FormRooms(done_rooms, target_rooms)) {
      Shutdown();
      return 3;
    }
    active = target_peers;
    done_rooms = target_rooms;
    ++step;
    std::fprintf(stderr, "step %d: registering/forming %d rooms, %d players\n", step, target_rooms, active);

    // Warmup: refresh all room links and let timers settle before measuring.
    const uint32_t warm_epoch = next_epoch_++;
    ResetSendState(active);
    if (cfg_.warmup_sec > 0) {
      StartTraffic(warm_epoch, active, NowNs());
      const int64_t end = NowNs() + static_cast<int64_t>(cfg_.warmup_sec * 1e9);
      while (NowNs() < end) SleepMs(5);
      StopTraffic();
      SleepMs(30);
    }
    ResetSendState(active);
    ResetRecvStats();
    RelaySnapshot start_snap;
    if (!WaitFreshSnapshot(&start_snap)) {
      std::fprintf(stderr, "relay_load_tool: start snapshot failed\n");
      Shutdown();
      return 2;
    }
    const int64_t window_wall_start = NowNs();
    const UdpSnmp snmp0 = ReadUdpSnmp();
    const UdpPortStats relay_udp0 = ReadUdpPortStats(cfg_.relay_port);
    CpuTimes relay_proc0, relay_thread0;
    bool have_relay_proc = ReadProcCpu(static_cast<pid_t>(cfg_.relay_pid), false, &relay_proc0);
    bool have_relay_thread = ReadProcCpu(static_cast<pid_t>(cfg_.relay_pid), true, &relay_thread0);
    const double tool_cpu0 = ToolCpuSec();
    const uint64_t pings0 = pings_answered_.load(std::memory_order_relaxed);
    const uint64_t tool_drops0 = ReadSocketDrops(socket_inodes_);
    const uint64_t srep0 = search_replies_sent_.load(std::memory_order_relaxed);
    const uint64_t brep0 = browser_replies_sent_.load(std::memory_order_relaxed);
    const uint64_t hb0 = heartbeats_sent_.load(std::memory_order_relaxed);

    const uint32_t meas_epoch = next_epoch_++;
    measure_epoch_.store(meas_epoch, std::memory_order_release);
    const int64_t t0 = NowNs();
    StartTraffic(meas_epoch, active, t0);
    const int64_t send_end = t0 + static_cast<int64_t>(cfg_.measure_sec * 1e9);
    while (NowNs() < send_end) {
      const int64_t left = send_end - NowNs();
      if (left > 2'000'000)
        SleepMs(1);
      else
        std::this_thread::yield();
    }
    StopTraffic();
    const int64_t t_send_end = NowNs();
    const uint64_t relay_rx_queue_at_stop = ReadUdpPortStats(cfg_.relay_port).rx_queue_bytes;
    if (cfg_.drain_ms > 0) SleepMs(cfg_.drain_ms);
    measure_epoch_.store(0, std::memory_order_release);

    uint64_t sent_unicast = 0, sent_broadcast = 0, sent_search = 0, send_errors = 0, pacer_skips = 0;
    for (int t = 0; t < send_threads_; ++t) {
      const SenderState& st = *sender_states_[t];
      sent_unicast += st.sent_unicast.load(std::memory_order_relaxed);
      sent_broadcast += st.sent_broadcast.load(std::memory_order_relaxed);
      sent_search += st.sent_search.load(std::memory_order_relaxed);
      send_errors += st.send_errors.load(std::memory_order_relaxed);
      pacer_skips += st.pacer_skips.load(std::memory_order_relaxed);
    }
    const uint64_t expected_deliveries =
        sent_unicast + sent_broadcast * static_cast<uint64_t>(cfg_.room_size - 1);
    TrafficAccount combined(0);
    uint64_t leak_packets = 0;
    uint64_t search_deliveries_hosts = 0, search_deliveries_non_hosts = 0;
    for (int t = 0; t < recv_threads_; ++t) {
      ReceiverState& rs = *recv_states_[t];
      std::lock_guard<std::mutex> lk(rs.mu);
      combined.AddSummaryOf(rs.account);
      leak_packets += rs.leak_packets;
      search_deliveries_hosts += rs.search_deliveries_hosts;
      search_deliveries_non_hosts += rs.search_deliveries_non_hosts;
    }
    combined.AddExpected(expected_deliveries);
    const TrafficSummary traffic = combined.Summary();
    const uint64_t search_deliveries_received = search_deliveries_hosts + search_deliveries_non_hosts;
    const uint64_t search_expected_all = search_expected_all_.load(std::memory_order_relaxed);
    const uint64_t search_expected_hosts = search_expected_hosts_.load(std::memory_order_relaxed);
    const uint64_t search_expected_non_hosts =
        search_expected_all >= search_expected_hosts ? search_expected_all - search_expected_hosts : 0;
    RelaySnapshot end_snap;
    if (!WaitFreshSnapshot(&end_snap)) {
      std::fprintf(stderr, "relay_load_tool: end snapshot failed\n");
      Shutdown();
      return 2;
    }
    const int64_t window_wall_end = NowNs();
    const UdpSnmp snmp1 = ReadUdpSnmp();
    const UdpPortStats relay_udp1 = ReadUdpPortStats(cfg_.relay_port);
    CpuTimes relay_proc1, relay_thread1;
    const bool have_relay_proc1 =
        have_relay_proc && ReadProcCpu(static_cast<pid_t>(cfg_.relay_pid), false, &relay_proc1);
    const bool have_relay_thread1 =
        have_relay_thread && ReadProcCpu(static_cast<pid_t>(cfg_.relay_pid), true, &relay_thread1);
    const double tool_cpu1 = ToolCpuSec();
    const ProcMemory relay_mem = RelayMemory(cfg_.relay_pid);
    const ProcMemory tool_mem = ReadProcMemory("/proc/self/status");
    const uint64_t pings1 = pings_answered_.load(std::memory_order_relaxed);
    const uint64_t tool_drops1 = ReadSocketDrops(socket_inodes_);
    const uint64_t srep1 = search_replies_sent_.load(std::memory_order_relaxed);
    const uint64_t brep1 = browser_replies_sent_.load(std::memory_order_relaxed);
    const uint64_t hb1 = heartbeats_sent_.load(std::memory_order_relaxed);
    const uint64_t relay_span_ms =
        end_snap.uptime_ms > start_snap.uptime_ms ? end_snap.uptime_ms - start_snap.uptime_ms : 0;
    const double wall_window_sec = static_cast<double>(window_wall_end - window_wall_start) / 1e9;
    const double window_sec = relay_span_ms > 0 ? static_cast<double>(relay_span_ms) / 1000.0 : wall_window_sec;
    const double send_sec = static_cast<double>(t_send_end - t0) / 1e9;
    const double traffic_sec = send_sec > 0 ? send_sec : cfg_.measure_sec;
    const double relay_proc_delta = have_relay_proc1 ? relay_proc1.cpu_sec - relay_proc0.cpu_sec : 0.0;
    const double relay_thread_delta =
        have_relay_thread1 ? relay_thread1.cpu_sec - relay_thread0.cpu_sec : 0.0;
    const double relay_proc_pct = window_sec > 0 ? 100.0 * relay_proc_delta / window_sec : 0.0;
    const double relay_thread_pct = window_sec > 0 ? 100.0 * relay_thread_delta / window_sec : 0.0;
    const double tool_cores = window_sec > 0 ? (tool_cpu1 - tool_cpu0) / window_sec : 0.0;
    const uint64_t rx_delta = end_snap.rx >= start_snap.rx ? end_snap.rx - start_snap.rx : 0;
    const uint64_t relayed_delta =
        end_snap.relayed >= start_snap.relayed ? end_snap.relayed - start_snap.relayed : 0;
    const uint64_t sendfail_delta =
        end_snap.sendfail >= start_snap.sendfail ? end_snap.sendfail - start_snap.sendfail : 0;
    const uint64_t drop_src_delta =
        end_snap.drop_src >= start_snap.drop_src ? end_snap.drop_src - start_snap.drop_src : 0;
    const uint64_t drop_dst_delta =
        end_snap.drop_dst >= start_snap.drop_dst ? end_snap.drop_dst - start_snap.drop_dst : 0;
    const uint64_t drop_rate_delta =
        end_snap.drop_rate >= start_snap.drop_rate ? end_snap.drop_rate - start_snap.drop_rate : 0;
    const uint64_t scans_delta = end_snap.bcast_peer_visits >= start_snap.bcast_peer_visits
                                     ? end_snap.bcast_peer_visits - start_snap.bcast_peer_visits
                                     : 0;
    const uint64_t relay_udp_drops_delta =
        relay_udp1.drops >= relay_udp0.drops ? relay_udp1.drops - relay_udp0.drops : 0;
    const uint64_t bdrop_peer = end_snap.budget_drop_peer >= start_snap.budget_drop_peer
                                    ? end_snap.budget_drop_peer - start_snap.budget_drop_peer
                                    : 0;
    const uint64_t bdrop_disc = end_snap.budget_drop_discovery >= start_snap.budget_drop_discovery
                                    ? end_snap.budget_drop_discovery - start_snap.budget_drop_discovery
                                    : 0;
    const uint64_t bdrop_unans = end_snap.budget_drop_unanswered >= start_snap.budget_drop_unanswered
                                     ? end_snap.budget_drop_unanswered - start_snap.budget_drop_unanswered
                                     : 0;
    const uint64_t bdrop_total = bdrop_peer + bdrop_disc + bdrop_unans;
    const bool valid = StepIsValid(end_snap.peers, active, end_snap.active_rooms, target_rooms, leak_packets);
    if (!valid) {
      std::fprintf(stderr,
                   "relay_load_tool: refusing invalid step %d: relay peers=%lld (expected %d), "
                   "active rooms=%lld (expected %d), leaks=%llu\n",
                   step, static_cast<long long>(end_snap.peers), active,
                   static_cast<long long>(end_snap.active_rooms), target_rooms,
                   static_cast<unsigned long long>(leak_packets));
      Shutdown();
      return 4;
    }
    const std::vector<std::string> hits = [&] {
      std::vector<std::string> h;
      if (relay_thread_pct >= cfg_.stop_relay_cpu * 100.0) h.push_back("relay_cpu");
      if (traffic.loss_pct > cfg_.stop_loss * 100.0) h.push_back("loss");
      if (traffic.p99_ms > cfg_.stop_p99_ms) h.push_back("latency");
      if (cfg_.max_peers > 0 && active >= cfg_.max_peers) h.push_back("peer_limit");
      if (bdrop_total > 0) h.push_back("budget_drop");
      return h;
    }();
    const bool loss_observed = traffic.loss_pct > 0.0 || traffic.loss > 0 ||
                               (snmp1.rcvbuf_errors > snmp0.rcvbuf_errors) ||
                               (relay_udp1.drops > relay_udp0.drops) ||
                               (tool_drops1 > tool_drops0);
    const char* limit_kind = hits.empty() ? "passing" : (loss_observed ? "ceiling" : "offered_load");
    std::ostringstream json;
    json << std::fixed << std::setprecision(4);
    auto HitList = [&]() {
      std::string s = "[";
      for (size_t i = 0; i < hits.size(); ++i) {
        if (i) s += ",";
        s += "\"" + hits[i] + "\"";
      }
      return s + "]";
    };
    const double search_tokens =
        cfg_.search_rate * static_cast<double>(std::max(0, active - 1)) +
        cfg_.unicast_pps * static_cast<double>(cfg_.room_size - 1) +
        cfg_.broadcast_pps * static_cast<double>(cfg_.room_size - 1);
    const double pct_all =
        search_expected_all > 0 ? 100.0 * static_cast<double>(search_deliveries_received) /
                                      static_cast<double>(search_expected_all)
                                : 0.0;
    const double pct_hosts =
        search_expected_hosts > 0 ? 100.0 * static_cast<double>(search_deliveries_hosts) /
                                        static_cast<double>(search_expected_hosts)
                                  : 0.0;
    const double pct_non_hosts =
        search_expected_non_hosts > 0 ? 100.0 * static_cast<double>(search_deliveries_non_hosts) /
                                            static_cast<double>(search_expected_non_hosts)
                                      : 0.0;
    const std::string expected_routing =
        !cfg_.routing_label.empty() ? cfg_.routing_label : end_snap.search_routing;
    const double pct_expected = expected_routing == "hosts" ? pct_hosts : pct_all;
    json << "{\"tool\":\"relay_load_tool\",\"version\":1,\"valid\":true"
         << ",\"step\":" << step << ",\"room_size\":" << cfg_.room_size
         << ",\"rooms\":" << target_rooms << ",\"players\":" << active
         << ",\"unicast_pps_per_dest\":" << cfg_.unicast_pps
         << ",\"broadcast_pps\":" << cfg_.broadcast_pps
         << ",\"payload_bytes\":" << cfg_.payload_size
         << ",\"search_share\":" << cfg_.search_share
         << ",\"search_rate_per_searcher\":" << cfg_.search_rate
         << ",\"searchers\":" << phase_searchers_
         << ",\"search_tokens_per_s_estimate\":" << search_tokens
         << ",\"configured_search_routing\":\"" << cfg_.routing_label << "\""
         << ",\"warmup_sec\":" << cfg_.warmup_sec << ",\"measure_sec\":" << cfg_.measure_sec
         << ",\"traffic_sec\":" << traffic_sec << ",\"window_sec\":" << window_sec
         << ",\"wall_window_sec\":" << wall_window_sec
         << ",\"sent_unicast\":" << sent_unicast << ",\"sent_broadcast\":" << sent_broadcast
         << ",\"sent_search\":" << sent_search << ",\"sent_total\":" << (sent_unicast + sent_broadcast + sent_search)
         << ",\"sent_unicast_per_s\":" << (sent_unicast / window_sec)
         << ",\"sent_broadcast_per_s\":" << (sent_broadcast / window_sec)
         << ",\"sent_search_per_s\":" << (sent_search / window_sec)
         << ",\"sent_total_per_s\":" << ((sent_unicast + sent_broadcast + sent_search) / window_sec)
         << ",\"search_deliveries_received\":" << search_deliveries_received
         << ",\"search_host_deliveries_received\":" << search_deliveries_hosts
         << ",\"search_non_host_deliveries_received\":" << search_deliveries_non_hosts
         << ",\"search_expected_deliveries_all\":" << search_expected_all
         << ",\"search_expected_deliveries_hosts\":" << search_expected_hosts
         << ",\"search_expected_deliveries_non_hosts\":" << search_expected_non_hosts
         << ",\"search_delivered_per_sent\":"
         << (sent_search > 0 ? static_cast<double>(search_deliveries_received) /
                                   static_cast<double>(sent_search)
                             : 0.0)
         << ",\"search_delivery_pct_all\":" << pct_all
         << ",\"search_delivery_pct_hosts\":" << pct_hosts
         << ",\"search_delivery_pct_non_hosts\":" << pct_non_hosts
         << ",\"search_delivery_pct_expected\":" << pct_expected
         << ",\"expected_deliveries\":" << expected_deliveries
         << ",\"expected_deliveries_per_s\":" << (expected_deliveries / window_sec)
         << ",\"received_unique_deliveries\":" << traffic.received_unique
         << ",\"received_deliveries_per_s\":" << (traffic.received_unique / window_sec)
         << ",\"duplicate_deliveries\":" << traffic.duplicates
         << ",\"stale_deliveries\":" << traffic.stale
         << ",\"loss_packets\":" << traffic.loss << ",\"loss_pct\":" << traffic.loss_pct
         << ",\"leak_packets\":" << leak_packets
         << ",\"latency_p50_ms\":" << traffic.p50_ms << ",\"latency_p99_ms\":" << traffic.p99_ms
         << ",\"latency_max_ms\":" << traffic.max_ms
         << ",\"latency_samples\":" << traffic.latency_samples
         << ",\"relay_rx_delta\":" << rx_delta << ",\"relay_relayed_delta\":" << relayed_delta
         << ",\"relay_rx_per_s\":" << (rx_delta / window_sec)
         << ",\"relay_relayed_per_s\":" << (relayed_delta / window_sec)
         << ",\"relay_sendfail_delta\":" << sendfail_delta
         << ",\"relay_drop_src_delta\":" << drop_src_delta
         << ",\"relay_drop_dst_delta\":" << drop_dst_delta
         << ",\"relay_drop_rate_delta\":" << drop_rate_delta
         << ",\"relay_sendfail_total\":" << end_snap.sendfail
         << ",\"relay_drop_src_total\":" << end_snap.drop_src
         << ",\"relay_drop_dst_total\":" << end_snap.drop_dst
         << ",\"relay_drop_rate_total\":" << end_snap.drop_rate
         << ",\"budget_drop_peer_delta\":" << bdrop_peer
         << ",\"budget_drop_discovery_delta\":" << bdrop_disc
         << ",\"budget_drop_unanswered_delta\":" << bdrop_unans
         << ",\"budget_drops_total_delta\":" << bdrop_total
         << ",\"bcast_peer_visits_delta\":" << scans_delta
         << ",\"bcast_peer_visits_per_s\":" << (scans_delta / window_sec)
         << ",\"relay_cpu_process_pct_of_core\":" << relay_proc_pct
         << ",\"relay_cpu_thread_pct_of_core\":" << relay_thread_pct
         << ",\"relay_cpu_cores\":" << (relay_proc_delta / window_sec)
         << ",\"tool_cpu_cores\":" << tool_cores
         << ",\"tool_cpu_pct_of_one_core\":" << (tool_cores * 100.0)
         << ",\"relay_rss_bytes\":" << relay_mem.rss_bytes
         << ",\"relay_rss_peak_bytes\":" << relay_mem.peak_rss_bytes
         << ",\"tool_rss_bytes\":" << tool_mem.rss_bytes
         << ",\"tool_rss_peak_bytes\":" << tool_mem.peak_rss_bytes
         << ",\"relay_peers\":" << end_snap.peers
         << ",\"relay_active_rooms\":" << end_snap.active_rooms
         << ",\"relay_search_routing\":\"" << end_snap.search_routing << "\""
         << ",\"relay_uptime_span_ms\":" << relay_span_ms
         << ",\"relay_rx_queue_bytes_at_stop\":" << relay_rx_queue_at_stop
         << ",\"relay_udp_rx_drops_delta\":" << relay_udp_drops_delta
         << ",\"limit_kind\":\"" << limit_kind << "\""
         << ",\"pings_answered_delta\":" << (pings1 - pings0)
         << ",\"heartbeats_sent_delta\":" << (hb1 - hb0)
         << ",\"search_replies_sent_delta\":" << (srep1 - srep0)
         << ",\"browser_replies_sent_delta\":" << (brep1 - brep0)
         << ",\"send_errors_delta\":" << send_errors
         << ",\"pacer_skips_delta\":" << pacer_skips
         << ",\"udp_kernel_in_datagrams_delta\":" << (snmp1.in_datagrams - snmp0.in_datagrams)
         << ",\"udp_kernel_out_datagrams_delta\":" << (snmp1.out_datagrams - snmp0.out_datagrams)
         << ",\"udp_kernel_in_errors_delta\":" << (snmp1.in_errors - snmp0.in_errors)
         << ",\"udp_kernel_rcvbuf_errors_delta\":" << (snmp1.rcvbuf_errors - snmp0.rcvbuf_errors)
         << ",\"udp_kernel_sndbuf_errors_delta\":" << (snmp1.sndbuf_errors - snmp0.sndbuf_errors)
         << ",\"udp_kernel_no_ports_delta\":" << (snmp1.no_ports - snmp0.no_ports)
         << ",\"tool_udp_rx_drops_delta\":" << (tool_drops1 >= tool_drops0 ? tool_drops1 - tool_drops0 : 0)
         << ",\"stop_reason\":\""
         << (hits.empty() ? "none" : hits[0]) << "\""
         << ",\"stop_hits\":" << HitList();
    if (hits.empty() && si + 1 == schedule.size()) json << ",\"schedule_end\":true";
    else json << ",\"schedule_end\":false";
    json << "}";
    const std::string line = json.str();
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
    if (output_) {
      output_ << line << "\n";
      output_.flush();
    }
    if (!hits.empty()) {
      std::fprintf(stderr, "stop: %s at %d rooms / %d players\n", hits[0].c_str(), target_rooms, active);
      break;
    }
  }
  Shutdown();
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  Config cfg;
  if (!ParseConfig(argc, argv, &cfg)) {
    Usage(argv[0]);
    return 2;
  }
#ifdef _WIN32
  WSADATA wsa{};
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 2;
#endif
  Engine engine(std::move(cfg));
  const int rc = engine.Run();
#ifdef _WIN32
  WSACleanup();
#endif
  return rc;
}

// Short end-to-end check of the relay load tool against a real loopback
// relay: registers a few peers, forms two rooms through LAN searches and
// game-port unicasts, sends in-room traffic, and verifies that both the
// relay's room table and the tool's receive counters show no cross-room leak.

#include <cstdio>

#ifdef _WIN32
int main() {
  std::printf("SKIP: relay_load_relay_test uses fork/exec on POSIX\n");
  return 0;
}
#else

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <netinet/in.h>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void Check(bool ok, const char* name) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", name);
    ++g_failures;
  }
}

bool PortPairFree(uint16_t port) {
  if (port == 0 || port >= 65534) return false;
  int u = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (u < 0) return false;
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(0x7f000001u);
  a.sin_port = htons(port);
  bool ok = bind(u, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0;
  close(u);
  if (!ok) return false;
  int t = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (t < 0) return false;
  sockaddr_in b{};
  b.sin_family = AF_INET;
  b.sin_addr.s_addr = htonl(0x7f000001u);
  b.sin_port = htons(static_cast<uint16_t>(port + 1));
  ok = bind(t, reinterpret_cast<sockaddr*>(&b), sizeof(b)) == 0;
  close(t);
  return ok;
}

uint16_t PickPortPair() {
  const uint32_t seed = static_cast<uint32_t>(
      std::chrono::steady_clock::now().time_since_epoch().count());
  for (int i = 0; i < 500; ++i) {
    const uint16_t p = static_cast<uint16_t>(30000 + ((seed + static_cast<uint32_t>(i) * 197) % 25000));
    if (PortPairFree(p)) return p;
  }
  return 0;
}

bool HttpGet(uint16_t port, const std::string& path, std::string* body) {
  int s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s < 0) return false;
  timeval tv{2, 0};
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  sockaddr_in dst{};
  dst.sin_family = AF_INET;
  dst.sin_port = htons(port);
  dst.sin_addr.s_addr = htonl(0x7f000001u);
  if (connect(s, reinterpret_cast<sockaddr*>(&dst), sizeof(dst)) != 0) {
    close(s);
    return false;
  }
  const std::string req = "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) + "\r\nConnection: close\r\n\r\n";
  size_t sent = 0;
  while (sent < req.size()) {
    const ssize_t n = send(s, req.data() + sent, req.size() - sent, 0);
    if (n <= 0) {
      close(s);
      return false;
    }
    sent += static_cast<size_t>(n);
  }
  std::string response;
  char buf[8192];
  for (;;) {
    const ssize_t n = recv(s, buf, sizeof(buf), 0);
    if (n <= 0) break;
    response.append(buf, static_cast<size_t>(n));
  }
  close(s);
  const size_t sep = response.find("\r\n\r\n");
  if (sep == std::string::npos || response.find(" 200 ") == std::string::npos) return false;
  *body = response.substr(sep + 4);
  return true;
}

bool JsonNumber(const std::string& json, const char* key, double* out) {
  const std::string needle = std::string("\"") + key + "\":";
  const size_t at = json.find(needle);
  if (at == std::string::npos) return false;
  const char* p = json.c_str() + at + needle.size();
  char* end = nullptr;
  const double v = std::strtod(p, &end);
  if (end == p) return false;
  *out = v;
  return true;
}

pid_t Spawn(const std::vector<std::string>& argv, const fs::path& log_path) {
  std::vector<char*> args;
  for (const auto& s : argv) args.push_back(const_cast<char*>(s.c_str()));
  args.push_back(nullptr);
  pid_t pid = fork();
  if (pid != 0) return pid;
  const int fd = open(log_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd >= 0) {
    dup2(fd, 1);
    dup2(fd, 2);
    close(fd);
  }
  execv(args[0], args.data());
  _exit(127);
}

bool WaitFile(const fs::path& path, int timeout_ms) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    std::error_code ec;
    if (fs::is_regular_file(path, ec) && fs::file_size(path, ec) >= 32) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return false;
}

bool WaitStatus(uint16_t http_port, int timeout_ms) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  std::string body;
  while (std::chrono::steady_clock::now() < deadline) {
    if (HttpGet(http_port, "/status", &body) && body.find("\"service\":\"relay\"") != std::string::npos)
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  return false;
}

void StopChild(pid_t pid) {
  if (pid <= 0) return;
  kill(pid, SIGTERM);
  int status = 0;
  for (int i = 0; i < 100; ++i) {
    if (waitpid(pid, &status, WNOHANG) == pid) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  kill(pid, SIGKILL);
  waitpid(pid, &status, 0);
}

std::string ReadFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

}  // namespace

int main(int argc, char** argv) {
  fs::path relay_exe, tool_exe;
  if (argc >= 3) {
    relay_exe = argv[1];
    tool_exe = argv[2];
  } else {
    const fs::path beside = fs::absolute(argv[0]).parent_path();
    relay_exe = beside / "larecomp_relay_server";
    tool_exe = beside / "larecomp_relay_load_tool";
  }
  if (!fs::is_regular_file(relay_exe) || !fs::is_regular_file(tool_exe)) {
    std::fprintf(stderr, "usage: %s <relay-server> <relay-load-tool>\n", argv[0]);
    return 2;
  }
  const uint16_t port = PickPortPair();
  Check(port != 0, "found a free loopback port pair");
  if (!port) return 1;
  const fs::path root = fs::temp_directory_path() /
                        ("larecomp_relay_load_test_" + std::to_string(getpid()) + "_" +
                         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  const fs::path data_dir = root / "data";
  fs::create_directories(data_dir);
  {
    std::ofstream cfg(data_dir / "server.toml", std::ios::binary | std::ios::trunc);
    cfg << "name = \"Relay Load Test\"\n"
        << "identity_master_key = \"\"\n"
        << "master = \"\"\n"
        << "max_peers_per_ip = 64\n"
        << "limit_peer_pps = 5000\n"
        << "limit_discovery_pps = 50\n"
        << "limit_unanswered_pps = 200\n";
  }
  const uint16_t http_port = static_cast<uint16_t>(port + 1);
  const fs::path relay_log = root / "relay.log";
  const fs::path tool_log = root / "tool.log";
  const fs::path tool_log2 = root / "tool2.log";
  pid_t relay_pid = Spawn(
      {relay_exe.string(), "--bind", "127.0.0.1", "--port", std::to_string(port), "--data-dir",
       data_dir.string()},
      relay_log);
  Check(relay_pid > 0, "start relay child");
  const fs::path key_path = data_dir / "relay_admin.key";
  Check(WaitFile(key_path, 5000) && WaitStatus(http_port, 5000), "relay answers on loopback");
  std::string key;
  {
    std::ifstream in(key_path);
    std::getline(in, key);
    while (!key.empty() && (key.back() == '\r' || key.back() == '\n' || key.back() == ' ')) key.pop_back();
  }
  std::string tool_out;
  pid_t tool_pid = -1;
  if (!key.empty()) {
    const std::vector<std::string> args = {
        tool_exe.string(), "--relay-port", std::to_string(port), "--relay-http-port",
        std::to_string(http_port), "--relay-admin-key-file", key_path.string(), "--relay-pid",
        std::to_string(relay_pid), "--room-size", "4", "--unicast-pps", "20", "--broadcast-pps", "2",
        "--size", "200", "--search-share", "0.5", "--search-rate", "2", "--rooms", "2", "--warmup-sec",
        "0.5", "--measure-sec", "1.0", "--drain-ms", "250", "--send-threads", "1", "--recv-threads",
        "2", "--stop-relay-cpu", "1000", "--stop-loss", "100", "--stop-p99-ms", "100000",
        "--ready-timeout", "5", "--routing-label", "all"};
    tool_pid = Spawn(args, tool_log);
    Check(tool_pid > 0, "start load tool child");
    int status = 0;
    bool exited = false;
    for (int i = 0; i < 800 && tool_pid > 0; ++i) {
      const pid_t r = waitpid(tool_pid, &status, WNOHANG);
      if (r == tool_pid) {
        exited = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (!exited && tool_pid > 0) {
      kill(tool_pid, SIGKILL);
      waitpid(tool_pid, &status, 0);
    }
    Check(exited && WIFEXITED(status) && WEXITSTATUS(status) == 0, "load tool exits 0");
    if (!(exited && WIFEXITED(status) && WEXITSTATUS(status) == 0)) {
      std::fprintf(stderr, "tool output:\n%s\n", ReadFile(tool_log).c_str());
      std::fprintf(stderr, "relay log:\n%s\n", ReadFile(relay_log).c_str());
    }
    tool_out = ReadFile(tool_log);
    // Keep only the JSON step line.
    const size_t brace = tool_out.find('{');
    if (brace != std::string::npos) tool_out = tool_out.substr(brace);
    const size_t nl = tool_out.find('\n');
    if (nl != std::string::npos) tool_out = tool_out.substr(0, nl);
    double rooms = 0, players = 0, loss = 100, leak = -1, received = 0;
    double sent_unicast = 0, sent_broadcast = 0, sent_search = 0, sent_total = 0;
    double expected = 0, loss_packets = -1, duplicates = -1, stale = -1;
    double search_received = 0, search_hosts = 0, search_non_hosts = 0;
    double search_expected_all = 0, search_expected_hosts = 0, search_expected_non_hosts = 0;
    double search_pct_all = 0, search_pct_expected = 0;
    Check(JsonNumber(tool_out, "rooms", &rooms) && rooms == 2.0, "tool reports two rooms");
    Check(JsonNumber(tool_out, "players", &players) && players == 8.0, "tool reports eight players");
    Check(JsonNumber(tool_out, "loss_pct", &loss) && loss < 1.0, "in-room traffic has under 1% loss");
    if (!(loss < 1.0)) std::fprintf(stderr, "tool JSON: %s\n", tool_out.c_str());
    Check(JsonNumber(tool_out, "leak_packets", &leak) && leak == 0.0, "no data packet reaches another room");
    Check(JsonNumber(tool_out, "received_unique_deliveries", &received) && received > 0,
          "peers receive in-room traffic");
    Check(JsonNumber(tool_out, "sent_unicast", &sent_unicast) &&
              JsonNumber(tool_out, "sent_broadcast", &sent_broadcast) &&
              JsonNumber(tool_out, "sent_search", &sent_search) &&
              JsonNumber(tool_out, "sent_total", &sent_total),
          "tool reports its sent counts");
    Check(sent_unicast > 0 && sent_broadcast > 0 && sent_search > 0 &&
              sent_total == sent_unicast + sent_broadcast + sent_search,
          "tool sent unicast, in-room broadcast and search traffic");
    Check(JsonNumber(tool_out, "search_deliveries_received", &search_received) &&
              JsonNumber(tool_out, "search_host_deliveries_received", &search_hosts) &&
              JsonNumber(tool_out, "search_non_host_deliveries_received", &search_non_hosts) &&
              JsonNumber(tool_out, "search_expected_deliveries_all", &search_expected_all) &&
              JsonNumber(tool_out, "search_expected_deliveries_hosts", &search_expected_hosts) &&
              JsonNumber(tool_out, "search_expected_deliveries_non_hosts", &search_expected_non_hosts) &&
              JsonNumber(tool_out, "search_delivery_pct_all", &search_pct_all) &&
              JsonNumber(tool_out, "search_delivery_pct_expected", &search_pct_expected),
          "tool reports search sent against delivered per target");
    Check(search_pct_all == 100.0 && search_pct_expected == 100.0,
          "all-routing expected delivery percentage is 100 for the configured mode");
    Check(tool_out.find("\"configured_search_routing\":\"all\"") != std::string::npos &&
              tool_out.find("\"relay_search_routing\":\"all\"") != std::string::npos,
          "tool records the configured and relay search routing mode");
    Check(search_expected_all > 0 &&
              search_expected_all == search_expected_hosts + search_expected_non_hosts,
          "search target counts cover hosts and non-hosts");
    Check(search_received == search_expected_all && search_hosts == search_expected_hosts &&
              search_non_hosts == search_expected_non_hosts,
          "every search reaches every target in the all routing mode");
    Check(JsonNumber(tool_out, "expected_deliveries", &expected) &&
              expected > 0 && expected == sent_unicast + sent_broadcast * 3.0,
          "expected deliveries equal unicast plus three broadcast copies");
    Check(JsonNumber(tool_out, "received_unique_deliveries", &received) && received == expected,
          "every expected in-room delivery arrives exactly once");
    Check(JsonNumber(tool_out, "loss_packets", &loss_packets) && loss_packets == 0 &&
              loss == 0,
          "in-room traffic has zero loss");
    Check(JsonNumber(tool_out, "duplicate_deliveries", &duplicates) && duplicates == 0 &&
              JsonNumber(tool_out, "stale_deliveries", &stale) && stale == 0,
          "in-room traffic has no duplicate or stale delivery");

    std::string state;
    Check(HttpGet(http_port, "/api/state?key=" + key, &state), "read relay room table");
    double relay_peers = 0;
    Check(JsonNumber(state, "peers", &relay_peers) && relay_peers == 8.0, "relay reports eight peers");
    std::map<std::string, int> room_counts;
    const size_t list_at = state.find("\"list\":[");
    const size_t edges_at = state.find("\"edges\":[", list_at);
    if (list_at != std::string::npos) {
      const std::string list = state.substr(list_at, edges_at == std::string::npos ? std::string::npos
                                                                                   : edges_at - list_at);
      size_t pos = 0;
      while ((pos = list.find("\"room\":\"", pos)) != std::string::npos) {
        pos += 8;
        const size_t end = list.find('"', pos);
        if (end == std::string::npos) break;
        ++room_counts[list.substr(pos, end - pos)];
        pos = end + 1;
      }
    }
    Check(room_counts.size() == 2, "relay room table has two rooms");
    bool four_each = room_counts.size() == 2;
    for (const auto& kv : room_counts)
      if (kv.second != 4) four_each = false;
    Check(four_each, "relay room table has four peers in each room");

    // A second tool run against the same relay still sees the first run's
    // peers (15 s expiry): the tool must refuse to report the step.
    const pid_t tool2 = Spawn(args, tool_log2);
    Check(tool2 > 0, "start second load tool against the same relay");
    int status2 = 0;
    bool exited2 = false;
    for (int i = 0; i < 800 && tool2 > 0; ++i) {
      const pid_t r = waitpid(tool2, &status2, WNOHANG);
      if (r == tool2) {
        exited2 = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (!exited2 && tool2 > 0) {
      kill(tool2, SIGKILL);
      waitpid(tool2, &status2, 0);
    }
    const std::string out2 = ReadFile(tool_log2);
    Check(exited2 && WIFEXITED(status2) && WEXITSTATUS(status2) != 0,
          "tool refuses a step when relay peers do not match");
    Check(out2.find('{') == std::string::npos, "invalid step emits no JSON report");
    Check(out2.find("refusing invalid step") != std::string::npos,
          "tool explains why it refused the invalid step");

    // Same loopback relay test with hosts routing: only hosts receive searches.
    StopChild(relay_pid);
    relay_pid = 0;
    {
      std::ofstream cfg(data_dir / "server.toml", std::ios::binary | std::ios::trunc);
      cfg << "name = \"Relay Load Test\"\n"
          << "identity_master_key = \"\"\n"
          << "master = \"\"\n"
          << "max_peers_per_ip = 64\n"
          << "limit_peer_pps = 5000\n"
          << "limit_discovery_pps = 50\n"
          << "limit_unanswered_pps = 200\n"
          << "search_routing = \"hosts\"\n";
    }
    relay_pid = Spawn(
        {relay_exe.string(), "--bind", "127.0.0.1", "--port", std::to_string(port), "--data-dir",
         data_dir.string()},
        root / "relay_hosts.log");
    Check(relay_pid > 0 && WaitStatus(http_port, 5000), "hosts-routing relay answers on loopback");
    std::vector<std::string> args3 = args;
    for (auto& s : args3)
      if (s == "all") s = "hosts";
    const fs::path tool_log3 = root / "tool_hosts.log";
    const pid_t tool3 = Spawn(args3, tool_log3);
    Check(tool3 > 0, "start load tool in hosts routing");
    int status3 = 0;
    bool exited3 = false;
    for (int i = 0; i < 800 && tool3 > 0; ++i) {
      const pid_t r = waitpid(tool3, &status3, WNOHANG);
      if (r == tool3) {
        exited3 = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (!exited3 && tool3 > 0) {
      kill(tool3, SIGKILL);
      waitpid(tool3, &status3, 0);
    }
    Check(exited3 && WIFEXITED(status3) && WEXITSTATUS(status3) == 0,
          "hosts-routing load tool exits 0");
    std::string out3 = ReadFile(tool_log3);
    const size_t b3 = out3.find('{');
    if (b3 != std::string::npos) out3 = out3.substr(b3);
    const size_t n3 = out3.find('\n');
    if (n3 != std::string::npos) out3 = out3.substr(0, n3);
    double h_sent = 0, h_recv = 0, h_hosts = 0, h_plain = 0;
    double h_exp_hosts = 0, h_exp_plain = 0, h_pct_hosts = 0, h_pct_plain = 0;
    double h_pct_all = 0, h_pct_expected = 0;
    Check(JsonNumber(out3, "sent_search", &h_sent) &&
              JsonNumber(out3, "search_deliveries_received", &h_recv) &&
              JsonNumber(out3, "search_host_deliveries_received", &h_hosts) &&
              JsonNumber(out3, "search_non_host_deliveries_received", &h_plain) &&
              JsonNumber(out3, "search_expected_deliveries_hosts", &h_exp_hosts) &&
              JsonNumber(out3, "search_expected_deliveries_non_hosts", &h_exp_plain) &&
              JsonNumber(out3, "search_delivery_pct_hosts", &h_pct_hosts) &&
              JsonNumber(out3, "search_delivery_pct_non_hosts", &h_pct_plain) &&
              JsonNumber(out3, "search_delivery_pct_all", &h_pct_all) &&
              JsonNumber(out3, "search_delivery_pct_expected", &h_pct_expected),
          "hosts-routing tool reports search targets");
    Check(h_sent > 0 && h_exp_hosts > 0 && h_exp_plain > 0 && h_hosts == h_exp_hosts &&
              h_plain == 0 && h_recv == h_hosts && h_pct_hosts == 100.0 && h_pct_plain == 0.0,
          "hosts routing delivers searches to every host target and no plain peer");
    Check(h_pct_expected == 100.0 && h_pct_expected == h_pct_hosts && h_pct_all < 100.0,
          "hosts-routing expected delivery percentage is 100, not the all-target percentage");
    Check(out3.find("\"configured_search_routing\":\"hosts\"") != std::string::npos &&
              out3.find("\"relay_search_routing\":\"hosts\"") != std::string::npos,
          "hosts-routing result records the mode");
  }
  StopChild(relay_pid);
  std::error_code ec;
  fs::remove_all(root, ec);
  if (g_failures) {
    std::fprintf(stderr, "relay_load_relay_test: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("relay_load_relay_test: PASS\n");
  return 0;
}
#endif

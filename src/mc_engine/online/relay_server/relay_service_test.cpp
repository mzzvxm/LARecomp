// Service lifecycle checks for the relay: --data-dir, /status, version and
// graceful stop. Runs the relay in a thread on loopback ports with a temporary
// data directory. No real server or network is contacted.
//
// Build standalone with the relay source included below (see the project's
// server test targets / build scripts).
#define main larecomp_relay_program_main
#include "relay_server.cpp"
#undef main
#include "../test_log_capture.h"

#include <cstdlib>

namespace {

bool PortPairFree(uint16_t port) {
  if (port == 0 || port >= 65535) return false;
  socket_t u = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (u == INVALID_SOCKET) return false;
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(0x7f000001);
  a.sin_port = htons(port);
  bool ok = bind(u, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0;
  LARECOMP_CLOSESOCK(u);
  if (!ok) return false;
  socket_t t = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (t == INVALID_SOCKET) return false;
  int yes = 1;
  setsockopt(t, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
  sockaddr_in b{};
  b.sin_family = AF_INET;
  b.sin_addr.s_addr = htonl(0x7f000001);
  b.sin_port = htons(static_cast<uint16_t>(port + 1));
  ok = bind(t, reinterpret_cast<sockaddr*>(&b), sizeof(b)) == 0;
  LARECOMP_CLOSESOCK(t);
  return ok;
}

uint16_t PickPortPair() {
  uint32_t seed = static_cast<uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count());
  for (int i = 0; i < 200; ++i) {
    const uint16_t port = static_cast<uint16_t>(20000 + ((seed + static_cast<uint32_t>(i) * 97) % 40000));
    if (PortPairFree(port)) return port;
  }
  return 0;
}

bool HttpRequest(uint16_t port, const std::string& request, std::string* response) {
  socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) return false;
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  addr.sin_addr.s_addr = htonl(0x7f000001);
  if (connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    LARECOMP_CLOSESOCK(s);
    return false;
  }
  if (!http::Send(s, request.data(), request.size(), http::Clock::now() + std::chrono::seconds(2))) {
    LARECOMP_CLOSESOCK(s);
    return false;
  }
  char buf[4096];
  const auto deadline = http::Clock::now() + std::chrono::seconds(3);
  while (http::Ready(s, false, deadline)) {
    const int n = recv(s, buf, sizeof(buf), 0);
    if (n <= 0) break;
    response->append(buf, static_cast<size_t>(n));
  }
  LARECOMP_CLOSESOCK(s);
  return true;
}

std::string GetHttp(uint16_t port, const std::string& path) {
  std::string response;
  if (!HttpRequest(port, "GET " + path + " HTTP/1.1\r\nHost: localhost\r\n\r\n", &response)) return "";
  return response;
}

bool WaitForStatus(uint16_t port, std::string* body) {
  for (int i = 0; i < 150; ++i) {
    const std::string response = GetHttp(port, "/status");
    if (response.find(" 200 ") != std::string::npos) {
      const size_t sep = response.find("\r\n\r\n");
      *body = sep == std::string::npos ? std::string() : response.substr(sep + 4);
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return false;
}

bool HasIntField(const std::string& json, const char* key, long long* out = nullptr) {
  const std::string needle = std::string("\"") + key + "\":";
  const size_t at = json.find(needle);
  if (at == std::string::npos) return false;
  size_t p = at + needle.size();
  if (p >= json.size()) return false;
  long long value = 0;
  bool digits = false;
  while (p < json.size() && json[p] >= '0' && json[p] <= '9') {
    value = value * 10 + (json[p] - '0');
    digits = true;
    ++p;
  }
  if (!digits) return false;
  if (out) *out = value;
  return true;
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
#endif
  int failures = 0;
  auto check = [&](bool ok, const char* name) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", name);
      ++failures;
    }
  };

#ifdef LARECOMP_SERVER_VERSION
  check(std::string(kServerVersion) == LARECOMP_SERVER_VERSION, "version macro is compiled in");
#else
  check(std::string(kServerVersion) == "unknown", "version is unknown when not defined");
#endif

  const auto unique = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  const fs::path root = fs::temp_directory_path() / ("larecomp_relay_service_" + unique);
  const fs::path data_dir = root / "data";
  const fs::path mods_dir = root / "shared-mods";
  fs::create_directories(data_dir / "mods" / "testmod");
  fs::create_directories(mods_dir / "testmod");
  {
    std::ofstream(mods_dir / "testmod" / "payload.bin", std::ios::binary) << "hello";
    std::ofstream(data_dir / "server.toml", std::ios::binary)
        << "name = \"Lifecycle Test\"\n"
        << "mods_dir = \"" << mods_dir.generic_string() << "\"\n";
  }
  const uint16_t port = PickPortPair();
  check(port != 0, "found a loopback port pair");
  if (!port) return 1;

  const fs::path log_path = root / "relay.log";
  TestLogCapture capture(log_path);
  check(capture.good(), "capture relay log");

  std::vector<std::string> arg_text = {
      "larecomp_relay_server", "--bind", "127.0.0.1", "--port", std::to_string(port),
      "--data-dir", data_dir.string()};
  std::vector<char*> args;
  for (auto& s : arg_text) args.push_back(s.data());
  int relay_rc = -1;
  std::thread relay([&] { relay_rc = larecomp_relay_program_main(static_cast<int>(args.size()), args.data()); });

  std::string status;
  check(WaitForStatus(static_cast<uint16_t>(port + 1), &status), "/status answers on loopback");
  check(status.find("\"service\":\"relay\"") != std::string::npos, "/status names the relay service");
  check(status.find(std::string("\"version\":\"") + kServerVersion + "\"") != std::string::npos,
        "/status carries the compiled-in version");
  check(status.find("\"started\":") != std::string::npos, "/status carries the start time");
  long long pid = -1;
  check(HasIntField(status, "pid", &pid) && pid == ProcessId(), "/status carries the process id");
  long long value = -1;
  check(HasIntField(status, "peers", &value) && value == 0, "/status reports zero peers");
  check(HasIntField(status, "hosts", &value) && value == 0, "/status reports zero hosts");
  check(HasIntField(status, "active_rooms", &value) && value == 0, "/status reports zero active rooms");
  check(status.find("\"draining\":false") != std::string::npos, "/status reports draining false");

  check(fs::exists(data_dir / "relay_state.txt"), "state file lives in the data directory");
  check(fs::exists(data_dir / "relay_admin.key"), "admin key lives in the data directory");
  const std::string manifest = GetHttp(static_cast<uint16_t>(port + 1), "/mods/manifest");
  check(manifest.find(" 200 ") != std::string::npos &&
            manifest.find("mod\ttestmod\t0\t1\t5\n") != std::string::npos,
        "mods_dir outside the data directory is served");

  // SIGTERM: save state and exit 0. Remove the state file first so the check
  // sees the save made while stopping, not the one made at startup.
  {
    std::error_code ec;
    fs::remove(data_dir / "relay_state.txt", ec);
    fs::remove(data_dir / "relay_state.txt.bak", ec);
  }
  std::raise(SIGTERM);
  relay.join();
  check(relay_rc == 0, "SIGTERM exits 0");
  bool state_saved = false;
  {
    std::ifstream in(data_dir / "relay_state.txt");
    std::string line;
    state_saved = static_cast<bool>(std::getline(in, line)) && line.rfind("next_vip ", 0) == 0;
  }
  check(state_saved, "SIGTERM saves relay_state.txt in the data directory");

  const std::string log = capture.Finish();
  check(log.find("version " + std::string(kServerVersion)) != std::string::npos,
        "startup log prints the version");
  check(log.find("relay stopping (saving state)") != std::string::npos, "stop is logged");
  {
    std::ifstream key_in(data_dir / "relay_admin.key");
    std::string key;
    std::getline(key_in, key);
    check(!key.empty() && log.find(key) == std::string::npos, "admin key never appears in the log");
  }

  std::error_code ec;
  fs::remove_all(root, ec);
  std::printf("relay service: %d failure(s)\n", failures);
  std::_Exit(failures ? 1 : 0);
}

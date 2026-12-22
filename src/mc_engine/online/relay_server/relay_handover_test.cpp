// Handover checks for the relay: two relay processes on loopback with disjoint
// vip_range values, fake peers on each, one drained over HTTP and one asked to
// stop announcing, with the other still serving. No real server is contacted.
//
// Usage: relay_handover_test [path-to-relay-server]
#define main larecomp_relay_program_main
#include "relay_server.cpp"
#undef main
#include "../test_host_env.h"

#include <cstdlib>
#ifndef _WIN32
#include <sys/wait.h>
#endif

namespace {

// A bounded budget for the relay startup and status waits of the whole test:
// a child relay that never answers must fail the checks in seconds, not hold
// the run for the nested retry counts.
http::Deadline g_handover_wait_budget = http::Clock::now() + std::chrono::seconds(40);

http::Deadline HandoverWaitDeadline(int timeout_ms) {
  const http::Deadline want = http::Clock::now() + std::chrono::milliseconds(timeout_ms);
  return want < g_handover_wait_budget ? want : g_handover_wait_budget;
}

bool HandoverPortFree(uint16_t port) {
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

bool HandoverUdpPortFree(uint16_t port) {
  socket_t u = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (u == INVALID_SOCKET) return false;
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(0x7f000001);
  a.sin_port = htons(port);
  const bool ok = bind(u, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0;
  LARECOMP_CLOSESOCK(u);
  return ok;
}

uint16_t HandoverPickPair(const std::vector<uint16_t>& used, bool udp_only = false) {
  const uint32_t seed = static_cast<uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count());
  for (int i = 0; i < 500; ++i) {
    const uint16_t p = static_cast<uint16_t>(20000 + ((seed + static_cast<uint32_t>(i) * 131) % 40000));
    bool clash = false;
    for (uint16_t u : used)
      if (p <= static_cast<uint16_t>(u + 4) && u <= static_cast<uint16_t>(p + 4)) clash = true;
    if (clash) continue;
    if (udp_only ? HandoverUdpPortFree(p) : HandoverPortFree(p)) return p;
  }
  return 0;
}

bool HandoverHttp(uint16_t port, const std::string& request, std::string* response,
                  http::Deadline deadline) {
  if (http::Clock::now() >= deadline) return false;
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
  if (!http::Send(s, request.data(), request.size(), deadline)) {
    LARECOMP_CLOSESOCK(s);
    return false;
  }
  char buf[4096];
  while (http::Ready(s, false, deadline)) {
    const int n = recv(s, buf, sizeof(buf), 0);
    if (n <= 0) break;
    response->append(buf, static_cast<size_t>(n));
  }
  LARECOMP_CLOSESOCK(s);
  return true;
}

std::string HandoverGet(uint16_t port, const std::string& path,
                        http::Deadline deadline = http::Clock::now() + std::chrono::seconds(5)) {
  std::string response;
  if (!HandoverHttp(port, "GET " + path + " HTTP/1.1\r\nHost: localhost\r\n\r\n", &response, deadline))
    return "";
  return response;
}

std::string HandoverPost(uint16_t port, const std::string& path,
                         http::Deadline deadline = http::Clock::now() + std::chrono::seconds(5)) {
  std::string response;
  if (!HandoverHttp(port,
                    "POST " + path + " HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) +
                    "\r\nContent-Length: 0\r\n\r\n",
                    &response, deadline))
    return "";
  return response;
}

std::string HandoverBody(const std::string& response) {
  const size_t sep = response.find("\r\n\r\n");
  return sep == std::string::npos ? std::string() : response.substr(sep + 4);
}

std::string HandoverAdminKey(const fs::path& dir) {
  std::ifstream in(dir / "relay_admin.key", std::ios::binary);
  std::string line;
  std::getline(in, line);
  while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
  return line;
}

bool HandoverWaitStatusUntil(uint16_t http_port, std::string* status, http::Deadline deadline) {
  for (;;) {
    if (http::Clock::now() >= deadline) return false;
    const std::string response = HandoverGet(http_port, "/status", deadline);
    if (response.find(" 200 ") != std::string::npos) {
      *status = HandoverBody(response);
      return true;
    }
    if (http::Clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
}

bool HandoverWaitStatus(uint16_t http_port, std::string* status) {
  return HandoverWaitStatusUntil(http_port, status, HandoverWaitDeadline(4000));
}

bool HandoverWaitStatusField(uint16_t http_port, const std::string& fragment, std::string* status) {
  const http::Deadline deadline = HandoverWaitDeadline(4000);
  for (;;) {
    std::string s;
    if (HandoverWaitStatusUntil(http_port, &s, deadline) && s.find(fragment) != std::string::npos) {
      if (status) *status = s;
      return true;
    }
    if (http::Clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
}

bool HandoverIntField(const std::string& json, const char* key, long long* out) {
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
  *out = value;
  return true;
}

bool HandoverStringField(const std::string& json, const char* key, std::string* out) {
  const std::string needle = std::string("\"") + key + "\":\"";
  const size_t at = json.find(needle);
  if (at == std::string::npos) return false;
  const size_t start = at + needle.size();
  const size_t end = json.find('"', start);
  if (end == std::string::npos) return false;
  *out = json.substr(start, end - start);
  return true;
}

uint32_t HandoverVip(const std::string& text) {
  uint32_t v = 0;
  larecomp::online::bind_detail::ParseDottedQuad(text, &v);
  return v;
}

bool HandoverReadStateNext(const fs::path& data_dir, uint32_t* out) {
  std::ifstream in(data_dir / "relay_state.txt");
  std::string name;
  unsigned value = 0;
  if (!(in >> name >> value) || name != "next_vip") return false;
  *out = value;
  return true;
}

struct HandoverChild {
  uint16_t port = 0;
  fs::path data_dir;
  fs::path log_path;
  std::string name;
  long long pid = -1;
#ifdef _WIN32
  HANDLE process = nullptr;
#else
  pid_t process = -1;
#endif
  bool exited = false;
  int exit_code = -1;

  ~HandoverChild() { Kill(); }

  static std::wstring QuoteW(const std::wstring& s) { return L"\"" + s + L"\""; }

  bool Start(const fs::path& exe, uint16_t p, fs::path dir, const std::string& label) {
    port = p;
    data_dir = std::move(dir);
    name = label;
    log_path = data_dir / "relay.log";
    fs::create_directories(data_dir);
#ifdef _WIN32
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE log_handle = CreateFileW(log_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log_handle == INVALID_HANDLE_VALUE) return false;
    SetHandleInformation(log_handle, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    std::wstring cmd = QuoteW(exe.wstring()) + L" --bind 127.0.0.1 --port " +
                       std::to_wstring(port) + L" --data-dir " + QuoteW(data_dir.wstring());
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = log_handle;
    si.hStdError = log_handle;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                   nullptr, nullptr, &si, &pi);
    CloseHandle(log_handle);
    if (!ok) return false;
    CloseHandle(pi.hThread);
    process = pi.hProcess;
    pid = static_cast<long long>(pi.dwProcessId);
    return true;
#else
    const pid_t child = fork();
    if (child < 0) return false;
    if (child == 0) {
      int fd = open(log_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
      if (fd < 0) fd = open("/dev/null", O_WRONLY);
      if (fd >= 0) {
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
      }
      // Do not pass the test's sockets (peers and listeners) on to the relay:
      // they would keep ports and descriptors alive in the child.
      long max_fd = sysconf(_SC_OPEN_MAX);
      if (max_fd < 0 || max_fd > 4096) max_fd = 4096;
      for (int other = STDERR_FILENO + 1; other < max_fd; ++other) close(other);
      std::vector<std::string> args = {exe.string(), "--bind", "127.0.0.1", "--port",
                                       std::to_string(port), "--data-dir", data_dir.string()};
      std::vector<char*> av;
      for (auto& a : args) av.push_back(a.data());
      av.push_back(nullptr);
      execv(exe.c_str(), av.data());
      _exit(127);
    }
    process = child;
    pid = child;
    return true;
#endif
  }

  int WaitExit(int timeout_ms) {
    if (exited) return exit_code;
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
      const auto elapsed =
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
#ifdef _WIN32
      if (process && WaitForSingleObject(process, 10) == WAIT_OBJECT_0) {
        DWORD code = 1;
        GetExitCodeProcess(process, &code);
        CloseHandle(process);
        process = nullptr;
        exited = true;
        exit_code = static_cast<int>(code);
        return exit_code;
      }
#else
      if (process > 0) {
        int status = 0;
        const pid_t r = waitpid(process, &status, WNOHANG);
        if (r == process) {
          process = -1;
          exited = true;
          exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : (128 + WTERMSIG(status));
          return exit_code;
        }
      }
#endif
      if (elapsed >= timeout_ms) return -999;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }

  bool SendSignal(int sig) {
#ifndef _WIN32
    if (process <= 0 || exited) return false;
    return kill(process, sig) == 0;
#else
    (void)sig;
    return false;
#endif
  }

  void Kill() {
    if (exited) return;
#ifdef _WIN32
    if (process) {
      TerminateProcess(process, 1);
      WaitForSingleObject(process, 2000);
      CloseHandle(process);
      process = nullptr;
    }
#else
    if (process > 0) {
      kill(process, SIGKILL);
      int status = 0;
      waitpid(process, &status, 0);
      process = -1;
    }
#endif
    exited = true;
  }
};

int HandoverRecvUdp(socket_t s, void* buf, int len, sockaddr_in* from, int timeout_ms) {
  const auto deadline = http::Clock::now() + std::chrono::milliseconds(timeout_ms);
  if (!http::Ready(s, false, deadline)) return -1;
  socklen_t fl = sizeof(*from);
  return static_cast<int>(recvfrom(s, static_cast<char*>(buf), len, 0,
                                   reinterpret_cast<sockaddr*>(from), &fl));
}

socket_t HandoverUdpClient() {
  socket_t s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == INVALID_SOCKET) return INVALID_SOCKET;
  sockaddr_in local{};
  local.sin_family = AF_INET;
  local.sin_addr.s_addr = htonl(0x7f000001);
  local.sin_port = 0;
  if (bind(s, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
    LARECOMP_CLOSESOCK(s);
    return INVALID_SOCKET;
  }
  return s;
}

struct HandoverPeer {
  socket_t sock = INVALID_SOCKET;
  sockaddr_in relay{};
  uint64_t sid = 0;
  uint32_t vip = 0;
  bool is_host = false;
  std::string gamertag;

  ~HandoverPeer() {
    if (sock != INVALID_SOCKET) LARECOMP_CLOSESOCK(sock);
  }

  RegisterMsg MakeRegister(uint8_t type) const {
    RegisterMsg m{};
    m.hdr.magic = kMagic;
    m.hdr.version = kProtocolVersion;
    m.hdr.type = type;
    m.session.session_id = sid;
    m.session.props[m.session.prop_count++] = {kOnlineVersionPropId, 2};
    m.session.virtual_ip = vip;
    m.session.host_port = 31000;
    m.session.max_players = 4;
    m.session.cur_players = 1;
    m.session.is_host = is_host ? 1 : 0;
    m.session.gamemode = 2;
    m.session.map = 5;
    std::snprintf(m.session.name, sizeof(m.session.name), "Session %s", gamertag.c_str());
    std::snprintf(m.session.gamertag, sizeof(m.session.gamertag), "%s", gamertag.c_str());
    return m;
  }

  bool Send(const void* data, int len) {
    return sendto(sock, static_cast<const char*>(data), len, 0,
                  reinterpret_cast<const sockaddr*>(&relay), sizeof(relay)) == len;
  }

  bool Register(uint64_t id, uint16_t relay_port, const char* tag, bool host,
                int timeout_ms = 4000) {
    sock = HandoverUdpClient();
    if (sock == INVALID_SOCKET) return false;
    relay = {};
    relay.sin_family = AF_INET;
    relay.sin_addr.s_addr = htonl(0x7f000001);
    relay.sin_port = htons(relay_port);
    sid = id;
    vip = 0;
    gamertag = tag;
    is_host = host;
    const RegisterMsg m = MakeRegister(static_cast<uint8_t>(MsgType::kRegister));
    if (!Send(&m, static_cast<int>(sizeof(m)))) return false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
      uint8_t buf[2048];
      sockaddr_in from{};
      const int n = HandoverRecvUdp(sock, buf, sizeof(buf), &from, 250);
      if (n < static_cast<int>(sizeof(MsgHeader))) continue;
      const auto* h = reinterpret_cast<const MsgHeader*>(buf);
      if (h->magic != kMagic || h->version != kProtocolVersion) continue;
      if (h->type == static_cast<uint8_t>(MsgType::kPing) && n >= static_cast<int>(sizeof(PingMsg))) {
        const auto* pm = reinterpret_cast<const PingMsg*>(buf);
        PingMsg pong{};
        pong.hdr.magic = kMagic;
        pong.hdr.version = kProtocolVersion;
        pong.hdr.type = static_cast<uint8_t>(MsgType::kPong);
        pong.token = pm->token;
        sendto(sock, reinterpret_cast<const char*>(&pong), sizeof(pong), 0,
               reinterpret_cast<const sockaddr*>(&from), sizeof(from));
      } else if (h->type == static_cast<uint8_t>(MsgType::kRegisterAck) &&
                 n >= static_cast<int>(sizeof(RegisterMsg))) {
        const auto* rm = reinterpret_cast<const RegisterMsg*>(buf);
        vip = rm->session.virtual_ip;
        return true;
      }
    }
    return false;
  }

  bool RegisterAgain(uint32_t* got_vip) {
    const RegisterMsg m = MakeRegister(static_cast<uint8_t>(MsgType::kRegister));
    if (!Send(&m, static_cast<int>(sizeof(m)))) return false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
      uint8_t buf[2048];
      sockaddr_in from{};
      const int n = HandoverRecvUdp(sock, buf, sizeof(buf), &from, 100);
      if (n < static_cast<int>(sizeof(MsgHeader))) continue;
      const auto* h = reinterpret_cast<const MsgHeader*>(buf);
      if (h->magic != kMagic || h->version != kProtocolVersion) continue;
      if (h->type == static_cast<uint8_t>(MsgType::kPing) && n >= static_cast<int>(sizeof(PingMsg))) {
        const auto* pm = reinterpret_cast<const PingMsg*>(buf);
        PingMsg pong{};
        pong.hdr.magic = kMagic;
        pong.hdr.version = kProtocolVersion;
        pong.hdr.type = static_cast<uint8_t>(MsgType::kPong);
        pong.token = pm->token;
        sendto(sock, reinterpret_cast<const char*>(&pong), sizeof(pong), 0,
               reinterpret_cast<const sockaddr*>(&from), sizeof(from));
      } else if (h->type == static_cast<uint8_t>(MsgType::kRegisterAck) &&
                 n >= static_cast<int>(sizeof(RegisterMsg))) {
        const auto* rm = reinterpret_cast<const RegisterMsg*>(buf);
        if (got_vip) *got_vip = rm->session.virtual_ip;
        return true;
      }
    }
    return false;
  }

  bool Query() {
    QueryMsg q{};
    q.hdr.magic = kMagic;
    q.hdr.version = kProtocolVersion;
    q.hdr.type = static_cast<uint8_t>(MsgType::kQuery);
    if (!Send(&q, static_cast<int>(sizeof(q)))) return false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
      uint8_t buf[2048];
      sockaddr_in from{};
      const int n = HandoverRecvUdp(sock, buf, sizeof(buf), &from, 100);
      if (n < static_cast<int>(sizeof(MsgHeader))) continue;
      const auto* h = reinterpret_cast<const MsgHeader*>(buf);
      if (h->magic == kMagic && h->version == kProtocolVersion &&
          h->type == static_cast<uint8_t>(MsgType::kList))
        return true;
    }
    return false;
  }

  bool Broadcast(uint16_t src_port, uint32_t token) {
    uint8_t out[sizeof(RelayMsg) + 16];
    auto* rm = reinterpret_cast<RelayMsg*>(out);
    rm->hdr.magic = kMagic;
    rm->hdr.version = kProtocolVersion;
    rm->hdr.type = static_cast<uint8_t>(MsgType::kRelay);
    rm->addr = 0;
    rm->src_port = src_port;
    rm->inner_len = 16;
    std::memcpy(out + sizeof(RelayMsg), &token, sizeof(token));
    return Send(out, static_cast<int>(sizeof(out)));
  }

  int DrainDeliveries(uint32_t from_vip, uint16_t src_port) {
    int count = 0;
    for (;;) {
      uint8_t buf[2048];
      sockaddr_in from{};
      socklen_t fl = sizeof(from);
      const int n = static_cast<int>(recvfrom(sock, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                                              reinterpret_cast<sockaddr*>(&from), &fl));
      if (n < 0) break;
      if (n < static_cast<int>(sizeof(MsgHeader))) continue;
      const auto* h = reinterpret_cast<const MsgHeader*>(buf);
      if (h->magic != kMagic || h->version != kProtocolVersion) continue;
      if (h->type == static_cast<uint8_t>(MsgType::kPing) && n >= static_cast<int>(sizeof(PingMsg))) {
        const auto* pm = reinterpret_cast<const PingMsg*>(buf);
        PingMsg pong{};
        pong.hdr.magic = kMagic;
        pong.hdr.version = kProtocolVersion;
        pong.hdr.type = static_cast<uint8_t>(MsgType::kPong);
        pong.token = pm->token;
        sendto(sock, reinterpret_cast<const char*>(&pong), sizeof(pong), 0,
               reinterpret_cast<const sockaddr*>(&from), sizeof(from));
        continue;
      }
      if (h->type == static_cast<uint8_t>(MsgType::kRelayDeliver) &&
          n >= static_cast<int>(sizeof(RelayMsg))) {
        const auto* rm = reinterpret_cast<const RelayMsg*>(buf);
        if (rm->addr == from_vip && rm->src_port == src_port) ++count;
      }
    }
    return count;
  }

  void Unregister() {
    const RegisterMsg m = MakeRegister(static_cast<uint8_t>(MsgType::kUnregister));
    Send(&m, static_cast<int>(sizeof(m)));
  }
};

bool HandoverDetails(uint16_t relay_port, uint32_t token, larecomp::browser::DetailsMsg* out) {
  socket_t s = HandoverUdpClient();
  if (s == INVALID_SOCKET) return false;
  larecomp::browser::DetailsMsg q{};
  q.hdr.magic = larecomp::browser::kMagic;
  q.hdr.version = larecomp::browser::kVersion;
  q.hdr.type = larecomp::browser::kDetailsQuery;
  q.token = token;
  sockaddr_in dst{};
  dst.sin_family = AF_INET;
  dst.sin_addr.s_addr = htonl(0x7f000001);
  dst.sin_port = htons(relay_port);
  bool ok = false;
  if (sendto(s, reinterpret_cast<const char*>(&q), sizeof(q), 0,
             reinterpret_cast<sockaddr*>(&dst), sizeof(dst)) == static_cast<int>(sizeof(q))) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
      uint8_t buf[2048];
      sockaddr_in from{};
      const int n = HandoverRecvUdp(s, buf, sizeof(buf), &from, 100);
      if (n < static_cast<int>(sizeof(larecomp::browser::DetailsMsg))) continue;
      const auto* h = reinterpret_cast<const larecomp::browser::Header*>(buf);
      if (h->magic == larecomp::browser::kMagic && h->version == larecomp::browser::kVersion &&
          h->type == larecomp::browser::kDetails) {
        std::memcpy(out, buf, sizeof(*out));
        if (out->token == token) {
          ok = true;
          break;
        }
      }
    }
  }
  LARECOMP_CLOSESOCK(s);
  return ok;
}

void HandoverWriteToml(const fs::path& dir, const std::string& text) {
  fs::create_directories(dir);
  std::ofstream out(dir / "server.toml", std::ios::binary | std::ios::trunc);
  out << text;
}

void HandoverDumpLog(const HandoverChild& child) {
  std::ifstream in(child.log_path, std::ios::binary);
  std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  std::fprintf(stderr, "--- %s log ---\n%s\n", child.name.c_str(), text.c_str());
}

fs::path HandoverFindRelayExe(int argc, char** argv) {
  if (argc >= 2 && argv[1] && argv[1][0]) return fs::path(argv[1]);
  if (const char* env = std::getenv("LARECOMP_RELAY_SERVER"); env && *env) return fs::path(env);
  std::string self = argc >= 1 && argv[0] ? argv[0] : "";
  size_t slash = self.find_last_of("\\/");
  const fs::path dir = slash == std::string::npos ? fs::path(".") : fs::path(self.substr(0, slash + 1));
#ifdef _WIN32
  return dir / "larecomp_relay_server.exe";
#else
  return dir / "larecomp_relay_server";
#endif
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  g_handover_wait_budget = http::Clock::now() + std::chrono::seconds(40);
  RaiseOpenFileLimit();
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
  const fs::path exe = HandoverFindRelayExe(argc, argv);
  check(fs::exists(exe), "relay server executable found");
  if (!fs::exists(exe)) return 1;

  const std::string unique = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  const fs::path root = fs::temp_directory_path() / ("larecomp_relay_handover_" + unique);
  fs::create_directories(root);

  std::vector<uint16_t> used_ports;
  const uint16_t port_a = HandoverPickPair(used_ports);
  used_ports.push_back(port_a);
  const uint16_t port_b = HandoverPickPair(used_ports);
  used_ports.push_back(port_b);
  const uint16_t port_c = HandoverPickPair(used_ports);
  used_ports.push_back(port_c);
  check(port_a && port_b && port_c, "found loopback port pairs for three relays");

  const fs::path dir_a = root / "relay-a", dir_b = root / "relay-b", dir_c = root / "relay-c";
  HandoverWriteToml(dir_a,
                    "name = \"Colour A\"\n"
                    "vip_range = \"10.20.0.2 10.20.255.254\"\n"
                    "public_http_port = 444\n"
                    "drain_max_sec = 30\n");
  HandoverWriteToml(dir_b,
                    "name = \"Colour B\"\n"
                    "vip_range = \"10.21.0.2 10.21.255.254\"\n"
                    "public_http_port = 444\n"
                    "drain_max_sec = 30\n");
  HandoverWriteToml(dir_c,
                    "name = \"Colour C\"\n"
                    "vip_range = \"10.22.0.2 10.22.255.254\"\n"
                    "public_http_port = 444\n"
                    "drain_max_sec = 3\n");

  HandoverChild child_a, child_b, child_c;
  check(child_a.Start(exe, port_a, dir_a, "a"), "start relay a");
  check(child_b.Start(exe, port_b, dir_b, "b"), "start relay b");
  check(child_c.Start(exe, port_c, dir_c, "c"), "start relay c");

  std::string status_a, status_b, status_c;
  check(HandoverWaitStatus(static_cast<uint16_t>(port_a + 1), &status_a), "relay a /status answers");
  check(HandoverWaitStatus(static_cast<uint16_t>(port_b + 1), &status_b), "relay b /status answers");
  check(HandoverWaitStatus(static_cast<uint16_t>(port_c + 1), &status_c), "relay c /status answers");

  {
    std::string version;
    long long pid = -1, started = -1;
    check(status_a.find("\"service\":\"relay\"") != std::string::npos, "status names service relay");
    check(HandoverStringField(status_a, "version", &version) && !version.empty(),
          "status carries a version");
    check(HandoverIntField(status_a, "started", &started) && started > 0, "status carries started");
    check(HandoverIntField(status_a, "pid", &pid) && pid == child_a.pid, "status pid matches relay a");
    long long n = -1;
    check(HandoverIntField(status_a, "peers", &n) && n == 0, "relay a starts with zero peers");
    check(HandoverIntField(status_a, "hosts", &n) && n == 0, "relay a starts with zero hosts");
    check(HandoverIntField(status_a, "active_rooms", &n) && n == 0,
          "relay a starts with zero active rooms");
    check(status_a.find("\"draining\":false") != std::string::npos, "relay a starts not draining");
  }

  larecomp::browser::DetailsMsg details{};
  check(HandoverDetails(port_a, 77, &details), "relay a answers details on its UDP port");
  check(details.token == 77 && details.http_port == 444, "public_http_port is announced in details");
  check(std::string(details.name) == "Colour A", "server name is announced in details");

  HandoverPeer peer_a, peer_b;
  check(peer_a.Register(0x1111111111111111ull, port_a, "Alpha", true), "fake peer registers on relay a");
  check(peer_b.Register(0x2222222222222222ull, port_b, "Bravo", false), "fake peer registers on relay b");
  const uint32_t vip_a = peer_a.vip, vip_b = peer_b.vip;
  check(vip_a >= HandoverVip("10.20.0.2") && vip_a <= HandoverVip("10.20.255.254"),
        "relay a hands out an address from its range");
  check(vip_b >= HandoverVip("10.21.0.2") && vip_b <= HandoverVip("10.21.255.254"),
        "relay b hands out an address from its range");
  check(vip_a != vip_b, "two relay colours give out different addresses");

  check(HandoverWaitStatusField(static_cast<uint16_t>(port_a + 1), "\"peers\":1", &status_a),
        "relay a sees its peer");
  check(HandoverWaitStatusField(static_cast<uint16_t>(port_b + 1), "\"peers\":1", &status_b),
        "relay b sees its peer");
  {
    uint32_t next_a = 0, next_b = 0;
    check(HandoverReadStateNext(dir_a, &next_a) && next_a >= HandoverVip("10.20.0.2") &&
              next_a <= HandoverVip("10.20.255.254"),
          "relay a state stays inside its range");
    check(next_a >= HandoverVip("10.20.0.2") + 256, "relay a reserves virtual addresses in blocks");
    check(HandoverReadStateNext(dir_b, &next_b) && next_b >= HandoverVip("10.21.0.2") &&
              next_b <= HandoverVip("10.21.255.254"),
          "relay b state stays inside its range");
  }

  // Drain relay a over loopback HTTP.
  const std::string key_a = HandoverAdminKey(dir_a);
  const std::string denied = HandoverPost(static_cast<uint16_t>(port_a + 1), "/drain");
  check(denied.find(" 403 ") != std::string::npos, "POST /drain without the admin key is refused");
  check(HandoverWaitStatus(static_cast<uint16_t>(port_a + 1), &status_a) &&
            status_a.find("\"draining\":false") != std::string::npos,
        "drain stays off without the admin key");
  const std::string drain_reply =
      HandoverPost(static_cast<uint16_t>(port_a + 1), "/drain?key=" + key_a);
  check(drain_reply.find(" 200 ") != std::string::npos &&
            HandoverBody(drain_reply).find("\"draining\":true") != std::string::npos,
        "POST /drain accepts");
  check(HandoverWaitStatusField(static_cast<uint16_t>(port_a + 1), "\"draining\":true", &status_a),
        "relay a reports draining");
  check(status_a.find("\"peers\":1") != std::string::npos, "draining relay keeps its peer count");
  uint32_t again_a = 0;
  check(peer_a.RegisterAgain(&again_a) && again_a == vip_a, "relay a still serves its peer while draining");
  check(peer_a.Query(), "relay a still answers its peer while draining");
  HandoverPeer peer_b2;
  check(peer_b2.Register(0x2222222222222223ull, port_b, "Bravo2", false),
        "fresh peer registers on relay b after relay a drained");
  check(peer_b2.vip >= HandoverVip("10.21.0.2") && peer_b2.vip <= HandoverVip("10.21.255.254") &&
            peer_b2.vip != vip_a && peer_b2.vip != vip_b,
        "fresh peer on relay b gets its own range and not relay a's served vip");
  uint32_t again_a2 = 0;
  check(peer_a.RegisterAgain(&again_a2) && again_a2 == vip_a,
        "relay a still acknowledges its peer while relay b takes the new peer");

  // Relay b keeps working.
  check(HandoverWaitStatus(static_cast<uint16_t>(port_b + 1), &status_b) &&
            status_b.find("\"draining\":false") != std::string::npos &&
            status_b.find("\"peers\":1") != std::string::npos,
        "relay b keeps serving and is not draining");
  uint32_t again_b = 0;
  check(peer_b.RegisterAgain(&again_b) && again_b == vip_b, "relay b still serves its peer");
  check(peer_b.Query(), "relay b still answers its peer");
  larecomp::browser::DetailsMsg details_b{};
  check(HandoverDetails(port_b, 78, &details_b) && details_b.http_port == 444 && details_b.token == 78,
        "relay b still answers details");

  // Drain stops the master announce.
  {
    const uint16_t master_port = HandoverPickPair(used_ports, true);
    used_ports.push_back(master_port);
    socket_t listener = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in la{};
    la.sin_family = AF_INET;
    la.sin_addr.s_addr = htonl(0x7f000001);
    la.sin_port = htons(master_port);
    bool listen_ok = listener != INVALID_SOCKET &&
                     bind(listener, reinterpret_cast<sockaddr*>(&la), sizeof(la)) == 0;
    {
      std::lock_guard<std::mutex> lk(g_ident_mtx);
      g_ident = Identity{};
      g_ident.master_host = "127.0.0.1";
      g_ident.master_port = master_port;
      g_ident.public_host = "127.0.0.1";
      g_ident.public_port = 31000;
    }
    for (size_t i = 0; i < sizeof(g_secret); ++i)
      g_secret[i] = static_cast<uint8_t>(0x5A ^ i);
    g_drain_active.store(false);
    std::thread(AnnounceLoop, static_cast<uint16_t>(31000), htonl(0x7f000001), 1).detach();
    uint8_t buf[2048];
    sockaddr_in from{};
    const int got = listen_ok ? HandoverRecvUdp(listener, buf, sizeof(buf), &from, 2500) : -1;
    bool first_announce = false;
    if (got >= static_cast<int>(sizeof(larecomp::browser::Header))) {
      const auto* h = reinterpret_cast<const larecomp::browser::Header*>(buf);
      first_announce = h->magic == larecomp::browser::kMagic && h->type == larecomp::browser::kAnnounce;
    }
    check(listen_ok && first_announce, "relay announces itself to the configured master");
    RequestDrain();
    const int after = listen_ok ? HandoverRecvUdp(listener, buf, sizeof(buf), &from, 2200) : -1;
    check(after < 0, "draining relay stops announcing to the master");
    if (listener != INVALID_SOCKET) LARECOMP_CLOSESOCK(listener);
  }

  // The drained relay exits 0 when its last peer leaves.
  peer_a.Unregister();
  check(child_a.WaitExit(5000) == 0, "drained relay exits 0 when its peers leave");
  check(child_b.WaitExit(50) == -999, "the other relay keeps running");
  check(HandoverWaitStatus(static_cast<uint16_t>(port_b + 1), &status_b) &&
            status_b.find("\"peers\":2") != std::string::npos,
        "relay b still reports its peer after relay a exited");
  check(peer_b.Query(), "relay b still serves after relay a exited");

  // SIGUSR1 (POSIX) or loopback POST /drain starts a drain capped by drain_max_sec.
  HandoverPeer peer_c;
  check(peer_c.Register(0x3333333333333333ull, port_c, "Charlie", false), "fake peer registers on relay c");
  check(HandoverWaitStatusField(static_cast<uint16_t>(port_c + 1), "\"peers\":1", &status_c),
        "relay c sees its peer");
  bool drain_started = false;
#ifndef _WIN32
  drain_started = child_c.SendSignal(SIGUSR1);
  check(drain_started, "SIGUSR1 reaches relay c");
#else
  const std::string c_drain =
      HandoverPost(static_cast<uint16_t>(port_c + 1), "/drain?key=" + HandoverAdminKey(dir_c));
  drain_started = c_drain.find(" 200 ") != std::string::npos;
#endif
  check(drain_started, "relay c receives a drain request");
  check(HandoverWaitStatusField(static_cast<uint16_t>(port_c + 1), "\"draining\":true", &status_c),
        "relay c reports draining");
  check(HandoverWaitStatus(static_cast<uint16_t>(port_c + 1), &status_c) &&
            status_c.find("\"peers\":1") != std::string::npos,
        "drain_max_sec relay still serves its peer while draining");
  const int c_code = child_c.WaitExit(8000);
  if (c_code != 0) HandoverDumpLog(child_c);
  check(c_code == 0, "drain exits 0 after drain_max_sec with a peer still connected");

  // Per-address cap on live peers.
  {
    const uint16_t port_f = HandoverPickPair(used_ports);
    used_ports.push_back(port_f);
    const fs::path dir_f = root / "relay-f";
    HandoverWriteToml(dir_f,
                      "name = \"Colour F\"\n"
                      "vip_range = \"10.23.0.2 10.23.255.254\"\n"
                      "max_peers_per_ip = 1\n"
                      "drain_max_sec = 30\n");
    HandoverChild child_f;
    check(port_f && child_f.Start(exe, port_f, dir_f, "f"), "start relay f");
    std::string status_f;
    check(HandoverWaitStatus(static_cast<uint16_t>(port_f + 1), &status_f), "relay f /status answers");
    HandoverPeer p1, p2;
    check(p1.Register(0x4444444444444441ull, port_f, "First", false), "first peer registers on relay f");
    check(!p2.Register(0x4444444444444442ull, port_f, "Second", false, 900),
          "second peer from the same address is refused");
    std::string status_f2;
    check(HandoverWaitStatus(static_cast<uint16_t>(port_f + 1), &status_f2) &&
              status_f2.find("\"peers\":1") != std::string::npos,
          "relay f holds only one peer from the address");
    check(p1.RegisterAgain(nullptr), "the first peer stays served");
    child_f.Kill();
  }

  // Discovery broadcast to 60 hosts is delivered once and charged per copy.
  {
    const uint16_t port_g = HandoverPickPair(used_ports);
    used_ports.push_back(port_g);
    const fs::path dir_g = root / "relay-g";
    HandoverWriteToml(dir_g,
                      "name = \"Colour G\"\n"
                      "vip_range = \"10.25.0.2 10.25.255.254\"\n"
                      "max_peers_per_ip = 200\n"
                      "limit_discovery_pps = 50\n"
                      "limit_peer_pps = 30\n"
                      "drain_max_sec = 30\n");
    HandoverChild child_g;
    check(port_g && child_g.Start(exe, port_g, dir_g, "g"), "start relay g");
    std::string status_g;
    check(HandoverWaitStatus(static_cast<uint16_t>(port_g + 1), &status_g), "relay g /status answers");
    std::vector<std::unique_ptr<HandoverPeer>> peers;
    bool all_registered = true;
    for (int i = 0; i < 61; ++i) {
      auto peer = std::make_unique<HandoverPeer>();
      char tag[16];
      std::snprintf(tag, sizeof(tag), "Big%d", i);
      if (!peer->Register(0x6000000000000000ull + static_cast<uint64_t>(i), port_g, tag, true)) {
        all_registered = false;
        break;
      }
      http::Nonblocking(peer->sock);
      peers.push_back(std::move(peer));
    }
    check(all_registered && peers.size() == 61, "61 peers register on relay g");
    check(HandoverWaitStatusField(static_cast<uint16_t>(port_g + 1), "\"peers\":61", &status_g),
          "relay g reports 61 peers");
    if (all_registered && peers.size() == 61) {
      HandoverPeer& sender = *peers[0];
      const uint32_t sender_vip = sender.vip;
      check(sender.Broadcast(kDiscoveryPort, 0x12345678u), "sender sends discovery broadcast one");
      check(sender.Broadcast(kDiscoveryPort, 0x12345679u), "sender sends discovery broadcast two");
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
      std::vector<int> got(peers.size(), 0);
      bool all_got = false;
      while (std::chrono::steady_clock::now() < deadline) {
        all_got = true;
        for (size_t i = 1; i < peers.size(); ++i) {
          got[i] += peers[i]->DrainDeliveries(sender_vip, kDiscoveryPort);
          if (got[i] < 1) all_got = false;
        }
        if (all_got) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      check(all_got, "discovery broadcast reaches all 60 other hosts");
      std::this_thread::sleep_for(std::chrono::milliseconds(150));
      for (size_t i = 1; i < peers.size(); ++i) {
        got[i] += peers[i]->DrainDeliveries(sender_vip, kDiscoveryPort);
      }
      int total = 0, max_per_peer = 0;
      for (size_t i = 1; i < peers.size(); ++i) {
        total += got[i];
        if (got[i] > max_per_peer) max_per_peer = got[i];
      }
      check(total == 60 && max_per_peer <= 1, "a second broadcast is charged per copy and dropped");
    }
    child_g.Kill();
  }

  // More than one vip block: the allocator switches to the ahead block.
  {
    const uint16_t port_h = HandoverPickPair(used_ports);
    used_ports.push_back(port_h);
    const fs::path dir_h = root / "relay-h";
    HandoverWriteToml(dir_h,
                      "name = \"Colour H\"\n"
                      "vip_range = \"10.26.0.2 10.26.255.254\"\n"
                      "max_peers_per_ip = 700\n"
                      "drain_max_sec = 30\n");
    HandoverChild child_h;
    check(port_h && child_h.Start(exe, port_h, dir_h, "h"), "start relay h");
    std::string status_h;
    check(HandoverWaitStatus(static_cast<uint16_t>(port_h + 1), &status_h), "relay h /status answers");
    std::vector<std::unique_ptr<HandoverPeer>> peers;
    std::unordered_set<uint32_t> vips;
    bool ok = true;
    for (int i = 0; i < 600; ++i) {
      auto peer = std::make_unique<HandoverPeer>();
      char tag[16];
      std::snprintf(tag, sizeof(tag), "Many%d", i);
      if (!peer->Register(0x7000000000000000ull + static_cast<uint64_t>(i), port_h, tag, false)) {
        ok = false;
        break;
      }
      if (peer->vip < HandoverVip("10.26.0.2") || peer->vip > HandoverVip("10.26.255.254") ||
          !vips.insert(peer->vip).second) {
        ok = false;
        break;
      }
      peers.push_back(std::move(peer));
    }
    check(ok && peers.size() == 600 && vips.size() == 600,
          "600 peers get distinct addresses across vip blocks");
    uint32_t max_vip = 0;
    for (uint32_t v : vips) if (v > max_vip) max_vip = v;
    check(max_vip > HandoverVip("10.26.0.2") + 255, "a peer is placed in a later vip block");
    uint32_t next_h = 0;
    check(HandoverReadStateNext(dir_h, &next_h) &&
              next_h >= HandoverVip("10.26.0.2") + 512 &&
              next_h <= HandoverVip("10.26.255.254"),
          "state reserves ahead blocks after more than 256 peers");
    child_h.Kill();
  }

  // Kill and restart: a served vip is re-adopted and not handed to a new peer.
  {
    const uint16_t port_r = HandoverPickPair(used_ports);
    used_ports.push_back(port_r);
    const fs::path dir_r = root / "relay-r";
    HandoverWriteToml(dir_r,
                      "name = \"Colour R\"\n"
                      "vip_range = \"10.27.0.2 10.27.255.254\"\n"
                      "max_peers_per_ip = 200\n"
                      "drain_max_sec = 30\n");
    HandoverChild child_r;
    check(port_r && child_r.Start(exe, port_r, dir_r, "r"), "start relay r");
    std::string status_r;
    check(HandoverWaitStatus(static_cast<uint16_t>(port_r + 1), &status_r), "relay r /status answers");
    HandoverPeer old_peer;
    check(old_peer.Register(0x8888888888888881ull, port_r, "Old", false),
          "peer registers before the kill");
    const uint32_t served_vip = old_peer.vip;
    uint32_t persisted = 0;
    check(HandoverReadStateNext(dir_r, &persisted) && persisted > served_vip &&
              persisted <= HandoverVip("10.27.255.254"),
          "the reserved block is persisted ahead of the served vip");
    child_r.Kill();
    HandoverChild child_r2;
    check(child_r2.Start(exe, port_r, dir_r, "r2"), "restart relay r on the same data directory");
    check(HandoverWaitStatus(static_cast<uint16_t>(port_r + 1), &status_r), "restarted relay r answers");
    HandoverPeer new_peer;
    check(new_peer.Register(0x8888888888888882ull, port_r, "New", false),
          "new peer registers first after the restart");
    check(new_peer.vip >= HandoverVip("10.27.0.2") && new_peer.vip <= HandoverVip("10.27.255.254") &&
              new_peer.vip != served_vip,
          "new peer does not reuse the served vip after restart");
    uint32_t readopted = 0;
    check(old_peer.RegisterAgain(&readopted) && readopted == served_vip,
          "restarted relay re-adopts the served vip after a kill");
    check(old_peer.Query(), "re-adopted peer stays served after restart");
    child_r2.Kill();
  }

  // Slow HTTP clients do not hold up a normal graceful stop.
  {
    const uint16_t port_s = HandoverPickPair(used_ports);
    used_ports.push_back(port_s);
    const fs::path dir_s = root / "relay-slow";
    const fs::path mods_s = dir_s / "mods";
    fs::create_directories(mods_s / "bigmod");
    {
      std::ofstream big(mods_s / "bigmod" / "big.bin", std::ios::binary);
      const std::string block(1 << 20, 'b');
      for (int i = 0; i < 8; ++i) big.write(block.data(), static_cast<std::streamsize>(block.size()));
    }
    HandoverWriteToml(dir_s,
                      "name = \"Slow\"\n"
                      "vip_range = \"10.28.0.2 10.28.255.254\"\n"
                      "mods_dir = \"" + mods_s.generic_string() + "\"\n"
                      "drain_max_sec = 30\n");
    HandoverChild child_s;
    check(port_s && child_s.Start(exe, port_s, dir_s, "slow"), "start slow-client relay");
    std::string status_s;
    check(HandoverWaitStatus(static_cast<uint16_t>(port_s + 1), &status_s),
          "slow-client relay /status answers");
    socket_t idle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(0x7f000001);
    sa.sin_port = htons(static_cast<uint16_t>(port_s + 1));
    check(idle != INVALID_SOCKET && connect(idle, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) == 0,
          "idle HTTP client connects to slow-client relay");
    socket_t slow = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int rcvbuf_size = 4096;
    bool download_started = false;
    if (slow != INVALID_SOCKET) {
      setsockopt(slow, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcvbuf_size),
                 sizeof(rcvbuf_size));
      if (connect(slow, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) == 0) {
        const std::string req =
            "GET /mods/file/bigmod/big.bin HTTP/1.1\r\nHost: localhost\r\n\r\n";
        send(slow, req.data(), static_cast<int>(req.size()), 0);
        if (http::Ready(slow, false, http::Clock::now() + std::chrono::seconds(2))) {
          char head[128];
          const int n = recv(slow, head, sizeof(head), 0);
          download_started = n > 0 && std::string(head, static_cast<size_t>(n)).rfind("HTTP/1.1 200", 0) == 0;
        }
      } else {
        LARECOMP_CLOSESOCK(slow);
        slow = INVALID_SOCKET;
      }
    }
    check(download_started, "slow mod download has started and the client stops reading");
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    std::error_code ec;
    fs::remove(dir_s / "relay_state.txt", ec);
    fs::remove(dir_s / "relay_state.txt.bak", ec);
    const auto stop_start = std::chrono::steady_clock::now();
    const std::string drain =
        HandoverPost(static_cast<uint16_t>(port_s + 1), "/drain?key=" + HandoverAdminKey(dir_s));
    const int s_code = child_s.WaitExit(6000);
    const auto stop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - stop_start)
                             .count();
    if (s_code != 0) HandoverDumpLog(child_s);
    check(drain.find(" 200 ") != std::string::npos && s_code == 0,
          "normal stop with slow HTTP clients exits 0");
    check(stop_ms < 2000, "normal stop with slow HTTP clients is bounded");
    check(fs::exists(dir_s / "relay_state.txt"), "slow-client stop saves relay_state.txt");
    {
      std::ifstream log_in(child_s.log_path, std::ios::binary);
      const std::string child_log((std::istreambuf_iterator<char>(log_in)),
                                  std::istreambuf_iterator<char>());
      check(child_log.find("shutdown deadline") == std::string::npos,
            "slow-client stop does not hit the shutdown deadline");
    }
    if (idle != INVALID_SOCKET) LARECOMP_CLOSESOCK(idle);
    if (slow != INVALID_SOCKET) LARECOMP_CLOSESOCK(slow);
    child_s.Kill();
  }

  // The UDP socket does not share a port with an existing bound socket.
  {
    const uint16_t port_occ = HandoverPickPair(used_ports);
    used_ports.push_back(port_occ);
    socket_t blocker = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in ba{};
    ba.sin_family = AF_INET;
    ba.sin_addr.s_addr = htonl(0x7f000001);
    ba.sin_port = htons(port_occ);
    int yes = 1;
    bool ok = blocker != INVALID_SOCKET && port_occ != 0 &&
              setsockopt(blocker, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes),
                         sizeof(yes)) == 0 &&
              bind(blocker, reinterpret_cast<sockaddr*>(&ba), sizeof(ba)) == 0;
    check(ok, "bind a blocking UDP socket");
    HandoverChild child_occ;
    const fs::path dir_occ = root / "relay-occ";
    HandoverWriteToml(dir_occ, "name = \"Occupied\"\nvip_range = \"10.24.0.2 10.24.255.254\"\n");
    check(ok && child_occ.Start(exe, port_occ, dir_occ, "occ"), "start relay on an occupied UDP port");
    const int occ_code = ok ? child_occ.WaitExit(2500) : -999;
    check(ok && occ_code != -999 && occ_code != 0, "relay refuses to bind an occupied UDP port");
    child_occ.Kill();
    if (blocker != INVALID_SOCKET) LARECOMP_CLOSESOCK(blocker);
  }

#ifndef _WIN32
  // SIGTERM on a real process: save state and exit 0.
  const uint16_t port_e = HandoverPickPair(used_ports);
  used_ports.push_back(port_e);
  const fs::path dir_e = root / "relay-e";
  HandoverWriteToml(dir_e, "name = \"Colour E\"\nvip_range = \"10.24.0.2 10.24.255.254\"\n");
  HandoverChild child_e;
  check(port_e && child_e.Start(exe, port_e, dir_e, "e"), "start relay e");
  std::string status_e;
  check(HandoverWaitStatus(static_cast<uint16_t>(port_e + 1), &status_e), "relay e /status answers");
  check(child_e.SendSignal(SIGTERM), "SIGTERM reaches relay e");
  const int e_code = child_e.WaitExit(5000);
  if (e_code != 0) HandoverDumpLog(child_e);
  check(e_code == 0, "SIGTERM exits 0");
  if (e_code != 0) child_e.Kill();
  check(fs::exists(dir_e / "relay_state.txt"), "SIGTERM keeps the state file");
#endif

  child_a.Kill();
  child_b.Kill();
  child_c.Kill();
  if (failures) {
    HandoverDumpLog(child_a);
    HandoverDumpLog(child_b);
  }
  std::error_code ec;
  fs::remove_all(root, ec);
  std::printf("relay handover: %d failure(s)\n", failures);
  std::_Exit(failures ? 1 : 0);
}

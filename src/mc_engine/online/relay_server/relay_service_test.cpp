// Service checks for the relay: --data-dir, version, /status, SIGTERM, mods_dir,
// loopback-only admin routes, persisted bans, safe config reload and exception
// guards. Runs the relay in a thread on loopback ports with a temporary data
// directory. No real server or network is contacted.
#define main larecomp_relay_program_main
#include "relay_server.cpp"
#undef main
#include "../test_log_capture.h"
#include "../test_host_env.h"

#include <cstdlib>
#include <stdexcept>

namespace {

// Bound the relay startup and status waits of the whole test: a relay whose
// HTTP thread never answers must fail the checks in under a minute instead of
// multiplying each request's deadline by the retry count.
http::Deadline g_service_wait_budget = http::Clock::now() + std::chrono::seconds(60);

http::Deadline ServiceWaitDeadline(int timeout_ms) {
  const http::Deadline want = http::Clock::now() + std::chrono::milliseconds(timeout_ms);
  return want < g_service_wait_budget ? want : g_service_wait_budget;
}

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
  const uint32_t seed = static_cast<uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count());
  for (int i = 0; i < 400; ++i) {
    const uint16_t port = static_cast<uint16_t>(20000 + ((seed + static_cast<uint32_t>(i) * 97) % 40000));
    if (PortPairFree(port)) return port;
  }
  return 0;
}

bool HttpRequestUntil(uint16_t port, const std::string& request, std::string* response,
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

bool HttpRequest(uint16_t port, const std::string& request, std::string* response) {
  return HttpRequestUntil(port, request, response, ServiceWaitDeadline(3000));
}

std::string GetHttpUntil(uint16_t port, const std::string& path, http::Deadline deadline) {
  std::string response;
  if (!HttpRequestUntil(port, "GET " + path + " HTTP/1.1\r\nHost: localhost:" + std::to_string(port) + "\r\n\r\n", &response, deadline))
    return "";
  return response;
}

std::string GetHttp(uint16_t port, const std::string& path) {
  return GetHttpUntil(port, path, ServiceWaitDeadline(3000));
}

std::string PostAdmin(uint16_t port, const std::string& path) {
  const auto host = "localhost:" + std::to_string(port);
  std::string response;
  HttpRequest(port, "POST " + path + " HTTP/1.1\r\nHost: " + host + "\r\nOrigin: http://" +
                    host + "\r\nContent-Length: 0\r\n\r\n", &response);
  return response;
}

std::string HttpBody(const std::string& response) {
  const size_t sep = response.find("\r\n\r\n");
  return sep == std::string::npos ? std::string() : response.substr(sep + 4);
}

bool WaitForStatusUntil(uint16_t port, std::string* body, http::Deadline deadline) {
  for (;;) {
    if (http::Clock::now() >= deadline) return false;
    const std::string response = GetHttpUntil(port, "/status", deadline);
    if (response.find(" 200 ") != std::string::npos) {
      *body = HttpBody(response);
      return true;
    }
    if (http::Clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
}

bool WaitForStatus(uint16_t port, std::string* body) {
  return WaitForStatusUntil(port, body, ServiceWaitDeadline(4000));
}

bool WaitForBodyUntil(uint16_t port, const std::string& path, const std::string& fragment,
                      std::string* body, http::Deadline deadline) {
  for (;;) {
    if (http::Clock::now() >= deadline) return false;
    const std::string response = GetHttpUntil(port, path, deadline);
    if (response.find(" 200 ") != std::string::npos) {
      const std::string b = HttpBody(response);
      if (b.find(fragment) != std::string::npos) {
        if (body) *body = b;
        return true;
      }
    }
    if (http::Clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
}

bool WaitForBody(uint16_t port, const std::string& path, const std::string& fragment, std::string* body,
                 int tries = 120) {
  (void)tries;
  return WaitForBodyUntil(port, path, fragment, body, ServiceWaitDeadline(5000));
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

socket_t ServiceUdpClient() {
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

bool ServiceDetails(uint16_t port, uint32_t token, larecomp::browser::DetailsMsg* out) {
  socket_t s = ServiceUdpClient();
  if (s == INVALID_SOCKET) return false;
  larecomp::browser::DetailsMsg q{};
  q.hdr.magic = larecomp::browser::kMagic;
  q.hdr.version = larecomp::browser::kVersion;
  q.hdr.type = larecomp::browser::kDetailsQuery;
  q.token = token;
  sockaddr_in dst{};
  dst.sin_family = AF_INET;
  dst.sin_addr.s_addr = htonl(0x7f000001);
  dst.sin_port = htons(port);
  bool ok = false;
  if (sendto(s, reinterpret_cast<const char*>(&q), sizeof(q), 0,
             reinterpret_cast<sockaddr*>(&dst), sizeof(dst)) == static_cast<int>(sizeof(q))) {
    const auto deadline = http::Clock::now() + std::chrono::milliseconds(400);
    while (http::Ready(s, false, deadline)) {
      uint8_t buf[2048];
      sockaddr_in from{};
      socklen_t fl = sizeof(from);
      const int n = recvfrom(s, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                             reinterpret_cast<sockaddr*>(&from), &fl);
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

// The same, asked again: one question or its answer can be lost on a busy machine.
bool ServiceDetailsAnswered(uint16_t port, uint32_t token, larecomp::browser::DetailsMsg* out) {
  for (int i = 0; i < 6; ++i)
    if (ServiceDetails(port, token, out)) return true;
  return false;
}

bool ServiceRegisterPeer(uint16_t port, uint64_t sid, const char* tag, uint32_t* out_vip,
                         int timeout_ms, bool unregister, bool once = false) {
  socket_t s = ServiceUdpClient();
  if (s == INVALID_SOCKET) return false;
  sockaddr_in dst{};
  dst.sin_family = AF_INET;
  dst.sin_addr.s_addr = htonl(0x7f000001);
  dst.sin_port = htons(port);
  RegisterMsg m{};
  m.hdr.magic = kMagic;
  m.hdr.version = kProtocolVersion;
  m.hdr.type = static_cast<uint8_t>(MsgType::kRegister);
  m.session.session_id = sid;
  m.session.props[m.session.prop_count++] = {kOnlineVersionPropId, 2};
  std::snprintf(m.session.gamertag, sizeof(m.session.gamertag), "%s", tag);
  std::snprintf(m.session.name, sizeof(m.session.name), "Session %s", tag);
  m.session.max_players = 4;
  m.session.cur_players = 1;
  bool ok = false;
  if (sendto(s, reinterpret_cast<const char*>(&m), sizeof(m), 0,
             reinterpret_cast<const sockaddr*>(&dst), sizeof(dst)) == static_cast<int>(sizeof(m))) {
    const auto deadline = http::Clock::now() + std::chrono::milliseconds(timeout_ms);
    auto again = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (http::Clock::now() < deadline) {
      if (!once && std::chrono::steady_clock::now() >= again) {  // lost on a busy machine: ask again
        again += std::chrono::milliseconds(500);
        sendto(s, reinterpret_cast<const char*>(&m), sizeof(m), 0, reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
      }
      if (!http::Ready(s, false, (std::min)(deadline, http::Clock::now() + std::chrono::milliseconds(50))))
        continue;
      uint8_t buf[2048];
      sockaddr_in from{};
      socklen_t fl = sizeof(from);
      const int n = static_cast<int>(recvfrom(s, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                                              reinterpret_cast<sockaddr*>(&from), &fl));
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
        sendto(s, reinterpret_cast<const char*>(&pong), sizeof(pong), 0,
               reinterpret_cast<const sockaddr*>(&from), sizeof(from));
      } else if (h->type == static_cast<uint8_t>(MsgType::kRegisterAck) &&
                 n >= static_cast<int>(sizeof(RegisterMsg))) {
        const auto* rm = reinterpret_cast<const RegisterMsg*>(buf);
        if (out_vip) *out_vip = rm->session.virtual_ip;
        ok = true;
        break;
      }
    }
  }
  if (ok && unregister) {
    m.hdr.type = static_cast<uint8_t>(MsgType::kUnregister);
    sendto(s, reinterpret_cast<const char*>(&m), sizeof(m), 0,
           reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
  }
  LARECOMP_CLOSESOCK(s);
  return ok;
}

struct ServicePeer {
  socket_t sock = INVALID_SOCKET;
  uint64_t sid = 0;
  uint32_t vip = 0;
  sockaddr_in relay{};

  ~ServicePeer() {
    if (sock != INVALID_SOCKET) LARECOMP_CLOSESOCK(sock);
  }

  bool Register(uint64_t id, uint16_t port, const char* tag, int timeout_ms = 2000, bool host = false) {
    sid = id;
    sock = ServiceUdpClient();
    if (sock == INVALID_SOCKET) return false;
    relay = {};
    relay.sin_family = AF_INET;
    relay.sin_addr.s_addr = htonl(0x7f000001);
    relay.sin_port = htons(port);
    RegisterMsg m{};
    m.hdr.magic = kMagic;
    m.hdr.version = kProtocolVersion;
    m.hdr.type = static_cast<uint8_t>(MsgType::kRegister);
    m.session.session_id = sid;
    m.session.props[m.session.prop_count++] = {kOnlineVersionPropId, 2};
    std::snprintf(m.session.gamertag, sizeof(m.session.gamertag), "%s", tag);
    std::snprintf(m.session.name, sizeof(m.session.name), "Session %s", tag);
    m.session.max_players = 4;
    m.session.cur_players = 1;
    m.session.is_host = host ? 1 : 0;
    if (sendto(sock, reinterpret_cast<const char*>(&m), sizeof(m), 0,
               reinterpret_cast<const sockaddr*>(&relay), sizeof(relay)) != static_cast<int>(sizeof(m)))
      return false;
    const auto deadline = http::Clock::now() + std::chrono::milliseconds(timeout_ms);
    auto again = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (http::Clock::now() < deadline) {
      if (std::chrono::steady_clock::now() >= again) {  // lost on a busy machine: ask again
        again += std::chrono::milliseconds(500);
        sendto(sock, reinterpret_cast<const char*>(&m), sizeof(m), 0, reinterpret_cast<const sockaddr*>(&relay),
               sizeof(relay));
      }
      if (!http::Ready(sock, false,
                       (std::min)(deadline, http::Clock::now() + std::chrono::milliseconds(50))))
        continue;
      uint8_t buf[2048];
      sockaddr_in from{};
      socklen_t fl = sizeof(from);
      const int n = static_cast<int>(recvfrom(sock, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                                              reinterpret_cast<sockaddr*>(&from), &fl));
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
        vip = reinterpret_cast<const RegisterMsg*>(buf)->session.virtual_ip;
        return true;
      }
    }
    return false;
  }

  bool SetHost(bool host, int timeout_ms = 2000) {
    RegisterMsg m{};
    m.hdr.magic = kMagic;
    m.hdr.version = kProtocolVersion;
    m.hdr.type = static_cast<uint8_t>(MsgType::kRegister);
    m.session.session_id = sid;
    m.session.props[m.session.prop_count++] = {kOnlineVersionPropId, 2};
    m.session.virtual_ip = vip;
    m.session.is_host = host ? 1 : 0;
    std::snprintf(m.session.name, sizeof(m.session.name), "Session Updated");
    std::snprintf(m.session.gamertag, sizeof(m.session.gamertag), "Updated");
    if (sendto(sock, reinterpret_cast<const char*>(&m), sizeof(m), 0,
               reinterpret_cast<const sockaddr*>(&relay), sizeof(relay)) != static_cast<int>(sizeof(m)))
      return false;
    const auto deadline = http::Clock::now() + std::chrono::milliseconds(timeout_ms);
    auto again = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (http::Clock::now() < deadline) {
      if (std::chrono::steady_clock::now() >= again) {  // lost on a busy machine: ask again
        again += std::chrono::milliseconds(500);
        sendto(sock, reinterpret_cast<const char*>(&m), sizeof(m), 0, reinterpret_cast<const sockaddr*>(&relay),
               sizeof(relay));
      }
      if (!http::Ready(sock, false,
                       (std::min)(deadline, http::Clock::now() + std::chrono::milliseconds(50))))
        continue;
      uint8_t buf[2048];
      sockaddr_in from{};
      socklen_t fl = sizeof(from);
      const int n = static_cast<int>(recvfrom(sock, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                                              reinterpret_cast<sockaddr*>(&from), &fl));
      if (n < static_cast<int>(sizeof(MsgHeader))) continue;
      const auto* h = reinterpret_cast<const MsgHeader*>(buf);
      if (h->magic == kMagic && h->version == kProtocolVersion &&
          h->type == static_cast<uint8_t>(MsgType::kRegisterAck))
        return true;
    }
    return false;
  }

  bool SendBroadcast(uint16_t src_port, uint32_t token) {
    return SendBroadcastRaw(src_port, reinterpret_cast<const uint8_t*>(&token), sizeof(token));
  }

  bool SendBroadcastRaw(uint16_t src_port, const uint8_t* data, uint16_t len) {
    uint8_t out[sizeof(RelayMsg) + kMaxInner];
    auto* rm = reinterpret_cast<RelayMsg*>(out);
    rm->hdr.magic = kMagic;
    rm->hdr.version = kProtocolVersion;
    rm->hdr.type = static_cast<uint8_t>(MsgType::kRelay);
    rm->addr = 0;
    rm->src_port = src_port;
    rm->inner_len = len;
    if (len) std::memcpy(out + sizeof(RelayMsg), data, len);
    return sendto(sock, reinterpret_cast<const char*>(out),
                  static_cast<int>(sizeof(RelayMsg) + len), 0,
                  reinterpret_cast<const sockaddr*>(&relay), sizeof(relay)) ==
           static_cast<int>(sizeof(RelayMsg) + len);
  }

  bool SendUnicast(uint32_t dest_vip, uint16_t src_port, uint32_t token) {
    return SendUnicastRaw(dest_vip, src_port, reinterpret_cast<const uint8_t*>(&token), sizeof(token));
  }

  bool SendUnicastRaw(uint32_t dest_vip, uint16_t src_port, const uint8_t* data, uint16_t len) {
    uint8_t out[sizeof(RelayMsg) + kMaxInner];
    auto* rm = reinterpret_cast<RelayMsg*>(out);
    rm->hdr.magic = kMagic;
    rm->hdr.version = kProtocolVersion;
    rm->hdr.type = static_cast<uint8_t>(MsgType::kRelay);
    rm->addr = dest_vip;
    rm->src_port = src_port;
    rm->inner_len = len;
    if (len) std::memcpy(out + sizeof(RelayMsg), data, len);
    return sendto(sock, reinterpret_cast<const char*>(out),
                  static_cast<int>(sizeof(RelayMsg) + len), 0,
                  reinterpret_cast<const sockaddr*>(&relay), sizeof(relay)) ==
           static_cast<int>(sizeof(RelayMsg) + len);
  }

  void SetNonblocking() { http::Nonblocking(sock); }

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
      if (h->type == static_cast<uint8_t>(MsgType::kRelayDeliver) &&
          n >= static_cast<int>(sizeof(RelayMsg))) {
        const auto* rm = reinterpret_cast<const RelayMsg*>(buf);
        if (rm->addr == from_vip && rm->src_port == src_port) ++count;
      }
    }
    return count;
  }

  void Unregister() {
    RegisterMsg m{};
    m.hdr.magic = kMagic;
    m.hdr.version = kProtocolVersion;
    m.hdr.type = static_cast<uint8_t>(MsgType::kUnregister);
    m.session.session_id = sid;
    sendto(sock, reinterpret_cast<const char*>(&m), sizeof(m), 0,
           reinterpret_cast<const sockaddr*>(&relay), sizeof(relay));
  }
};

// A server or player line as a game receives it.
struct ChatGot {
  uint32_t id = 0;
  std::string name, text;
};

void AckChat(ServicePeer& p, uint32_t id) {
  uint8_t out[sizeof(MsgHeader) + sizeof(larecomp::chat::AckBody)];
  const MsgHeader h{kMagic, kProtocolVersion, larecomp::chat::kChatDeliverAck};
  const larecomp::chat::AckBody ack{id};
  std::memcpy(out, &h, sizeof(h));
  std::memcpy(out + sizeof(h), &ack, sizeof(ack));
  sendto(p.sock, reinterpret_cast<const char*>(out), static_cast<int>(sizeof(out)), 0,
         reinterpret_cast<const sockaddr*>(&p.relay), sizeof(p.relay));
}

// The next chat line on a peer's socket, skipping other datagrams. ack false plays a game that never answers.
bool RecvChat(ServicePeer& p, ChatGot* got, int timeout_ms, bool ack = true) {
  const auto deadline = http::Clock::now() + std::chrono::milliseconds(timeout_ms);
  for (;;) {
    if (!http::Ready(p.sock, false, (std::max)(deadline, http::Clock::now() + std::chrono::milliseconds(1))))
      return false;
    uint8_t buf[2048];
    const int n = static_cast<int>(recv(p.sock, reinterpret_cast<char*>(buf), sizeof(buf), 0));
    larecomp::chat::DeliverBody body{};
    constexpr int kHead = sizeof(MsgHeader) + sizeof(body);
    if (n >= kHead && reinterpret_cast<const MsgHeader*>(buf)->type == larecomp::chat::kChatDeliver) {
      std::memcpy(&body, buf + sizeof(MsgHeader), sizeof(body));
      if (n != kHead + body.len) return false;
      got->id = body.id;
      got->name.assign(body.name, strnlen(body.name, sizeof(body.name)));
      got->text.assign(reinterpret_cast<const char*>(buf + kHead), body.len);
      if (ack) AckChat(p, body.id);
      return true;
    }
    if (http::Clock::now() >= deadline) return false;
  }
}

void SendChat(ServicePeer& p, uint32_t seq, const std::string& text) {
  uint8_t out[sizeof(MsgHeader) + sizeof(larecomp::chat::SendBody) + larecomp::chat::kTextMax];
  const MsgHeader h{kMagic, kProtocolVersion, larecomp::chat::kChatSend};
  const larecomp::chat::SendBody body{seq, static_cast<uint16_t>(text.size())};
  std::memcpy(out, &h, sizeof(h));
  std::memcpy(out + sizeof(h), &body, sizeof(body));
  std::memcpy(out + sizeof(h) + sizeof(body), text.data(), text.size());
  sendto(p.sock, reinterpret_cast<const char*>(out), static_cast<int>(sizeof(h) + sizeof(body) + text.size()), 0,
         reinterpret_cast<const sockaddr*>(&p.relay), sizeof(p.relay));
}

std::string PercentAll(const std::string& s) {
  static const char* const hex = "0123456789ABCDEF";
  std::string o;
  for (const unsigned char c : s) o += {'%', hex[c >> 4], hex[c & 15]};
  return o;
}

// A request to the panel as given: its own deadline, so a late test is not cut off by the startup budget.
std::string Panel(uint16_t port, const std::string& method, const std::string& path, const char* origin) {
  const std::string host = "localhost:" + std::to_string(port);
  std::string request = method + " " + path + " HTTP/1.1\r\nHost: " + host + "\r\n";
  if (origin) request += std::string("Origin: ") + (*origin ? origin : ("http://" + host).c_str()) + "\r\n";
  std::string response;
  HttpRequestUntil(port, request + "Content-Length: 0\r\n\r\n", &response,
                   http::Clock::now() + std::chrono::seconds(5));
  return response;
}

std::atomic<bool> g_test_slow_mods_entered{false};
std::atomic<bool> g_test_slow_mods_release{false};

void WriteFile(const fs::path& path, const std::string& text) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << text;
}

std::string ReadFirstLine(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::string line;
  std::getline(in, line);
  while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
  return line;
}

// An ordinary stop (no drain) sends the players nothing. Run as a process of its own (--ordinary-stop):
// a relay can be started and stopped once in a process.
int OrdinaryStop() {
#ifdef _WIN32
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
#endif
  const fs::path dir = fs::temp_directory_path() /
                       ("larecomp_relay_stop_" + std::to_string(http::Clock::now().time_since_epoch().count()));
  fs::create_directories(dir);
  WriteFile(dir / "server.toml", "identity_master_key = \"\"\n");
  const uint16_t port = PickPortPair();
  std::vector<std::string> arg_text = {"larecomp_relay_server", "--bind",     "127.0.0.1", "--port",
                                       std::to_string(port),    "--data-dir", dir.string()};
  std::vector<char*> args;
  for (auto& s : arg_text) args.push_back(s.data());
  std::atomic<int> rc{-1};
  std::thread relay([&] { rc = larecomp_relay_program_main(static_cast<int>(args.size()), args.data()); });
  int result = 1;
  {
    ServicePeer p;
    std::string status;
    ChatGot got;
    if (port && WaitForStatus(static_cast<uint16_t>(port + 1), &status) &&
        p.Register(0x7f30000000000001ull, port, "Stays")) {
      p.SetNonblocking();
      // A line first, so that silence below means no line and not a player nothing reaches.
      const std::string key = ReadFirstLine(dir / "relay_admin.key");
      const bool said = Panel(static_cast<uint16_t>(port + 1), "POST", "/api/say?key=" + key + "&text=here", "")
                                .find(" 200 ") != std::string::npos &&
                        RecvChat(p, &got, 2000) && got.text == "here";
      std::this_thread::sleep_for(std::chrono::milliseconds(300));  // its ack is in
      while (RecvChat(p, &got, 100)) {
      }
      std::raise(SIGTERM);
      relay.join();
      const bool quiet = !RecvChat(p, &got, 500);
      if (!said) std::fprintf(stderr, "FAIL: the line before the stop did not arrive\n");
      if (!quiet) std::fprintf(stderr, "FAIL: an ordinary stop sent \"%s\"\n", got.text.c_str());
      result = said && quiet && rc.load() == 0 ? 0 : 1;
    }
  }
  if (relay.joinable()) std::_Exit(1);
  std::error_code ec;
  fs::remove_all(dir, ec);
  return result;
}

#ifdef LARECOMP_RELAY_TESTING
// A player of a relay with the nick check on: proves a name, then registers on the same socket.
bool ProveAndRegister(ServicePeer& p, uint64_t sid, uint16_t port, const std::string& nick,
                      const uint8_t (&master_secret)[64]) {
  namespace ident = larecomp::identity;
  uint8_t secret[64], public_key[32], seed[32] = {};
  seed[0] = static_cast<uint8_t>(sid);
  crypto_eddsa_key_pair(secret, public_key, seed);
  socket_t s = ServiceUdpClient();
  if (s == INVALID_SOCKET) return false;
  sockaddr_in relay{};
  relay.sin_family = AF_INET;
  relay.sin_addr.s_addr = htonl(0x7f000001);
  relay.sin_port = htons(port);
  auto ask = [&](const void* q, size_t len, uint8_t want, void* answer, size_t answer_len) {
    for (int attempt = 0; attempt < 6; ++attempt) {
      sendto(s, static_cast<const char*>(q), static_cast<int>(len), 0, reinterpret_cast<const sockaddr*>(&relay),
             sizeof(relay));
      const auto deadline = http::Clock::now() + std::chrono::milliseconds(500);
      while (http::Ready(s, false, deadline)) {
        uint8_t buf[2048];
        const int n = static_cast<int>(recvfrom(s, reinterpret_cast<char*>(buf), sizeof(buf), 0, nullptr, nullptr));
        if (n < static_cast<int>(answer_len) || reinterpret_cast<const MsgHeader*>(buf)->type != want) continue;
        std::memcpy(answer, buf, answer_len);
        return true;
      }
    }
    return false;
  };
  ident::HelloMsg hello{};
  hello.hdr.magic = kMagic;
  hello.hdr.version = kProtocolVersion;
  hello.hdr.type = ident::kHello;
  hello.token = 1;
  ident::ChallengeMsg challenge{};
  bool ok = ask(&hello, sizeof(hello), ident::kChallenge, &challenge, sizeof(challenge));
  ident::ProofMsg q{};
  q.hdr.magic = kMagic;
  q.hdr.version = kProtocolVersion;
  q.hdr.type = ident::kProof;
  q.token = 2;
  std::memcpy(q.nonce, challenge.nonce, 16);
  std::snprintf(q.relay, sizeof(q.relay), "127.0.0.1:%u", unsigned(port));
  q.ticket.body.version = ident::kTicketVersion;
  q.ticket.body.nick_len = static_cast<uint8_t>(nick.size());
  std::memcpy(q.ticket.body.nick, nick.data(), nick.size());
  std::memcpy(q.ticket.body.pubkey, public_key, 32);
  q.ticket.body.expires = static_cast<uint64_t>(ident::NowUnix()) + 3600;
  const std::string ticket = ident::TicketMessage(q.ticket.body);
  crypto_eddsa_sign(q.ticket.sig, master_secret, reinterpret_cast<const uint8_t*>(ticket.data()), ticket.size());
  const std::string proof = ident::ProofMessage(q.nonce, q.relay, q.ticket);
  crypto_eddsa_sign(q.sig, secret, reinterpret_cast<const uint8_t*>(proof.data()), proof.size());
  ident::ProofAckMsg ack{};
  ok = ok && ask(&q, sizeof(q), ident::kProofAck, &ack, sizeof(ack)) && ack.status == ident::kProofOk;
  LARECOMP_CLOSESOCK(s);
  return ok && p.Register(sid, port, nick.c_str());
}

bool ListAnswered(ServicePeer& p) {
  p.SetNonblocking();
  uint8_t buf[2048];
  while (recv(p.sock, reinterpret_cast<char*>(buf), sizeof(buf), 0) > 0) {
  }
  MsgHeader query{};
  query.magic = kMagic;
  query.version = kProtocolVersion;
  query.type = static_cast<uint8_t>(MsgType::kQuery);
  for (int attempt = 0; attempt < 4; ++attempt) {
    sendto(p.sock, reinterpret_cast<const char*>(&query), sizeof(query), 0,
           reinterpret_cast<const sockaddr*>(&p.relay), sizeof(p.relay));
    const auto deadline = http::Clock::now() + std::chrono::milliseconds(300);
    while (http::Ready(p.sock, false, deadline)) {
      const int n = static_cast<int>(recv(p.sock, reinterpret_cast<char*>(buf), sizeof(buf), 0));
      if (n >= static_cast<int>(sizeof(MsgHeader)) &&
          reinterpret_cast<const MsgHeader*>(buf)->type == static_cast<uint8_t>(MsgType::kList))
        return true;
    }
  }
  return false;
}

// After a deploy the old relay drains and gets no more proofs from its players. Run as a process of its
// own (--drain-admission): the relay's clock is moved on past the ten minutes a proof lasts.
int DrainAdmission() {
#ifdef _WIN32
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
#endif
  uint8_t master_secret[64], master_public[32], seed[32] = {7};
  crypto_eddsa_key_pair(master_secret, master_public, seed);
  const fs::path dir = fs::temp_directory_path() /
                       ("larecomp_relay_drain_" + std::to_string(http::Clock::now().time_since_epoch().count()));
  fs::create_directories(dir);
  WriteFile(dir / "server.toml", "identity_master_key = \"" + larecomp::identity::ToHex(master_public, 32) +
                                     "\"\nidentity_master = \"127.0.0.1:1\"\nidentity_grace_sec = 1\n");
  const uint16_t port = PickPortPair();
  std::vector<std::string> arg_text = {"larecomp_relay_server", "--bind",     "127.0.0.1", "--port",
                                       std::to_string(port),    "--data-dir", dir.string()};
  std::vector<char*> args;
  for (auto& s : arg_text) args.push_back(s.data());
  g_test_session_timeout_ms.store(1000000000);
  std::thread relay([&] { larecomp_relay_program_main(static_cast<int>(args.size()), args.data()); });
  auto move_on = [](int seconds) {
    g_test_now_offset_ms.fetch_add(int64_t(seconds) * 1000);
    std::this_thread::sleep_for(std::chrono::milliseconds(1600));  // a sweep has run
  };
  int failed = 0;
  auto expect = [&](bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++failed;
    }
  };
  ServicePeer lapses, stays;
  std::string status;
  const bool up = port && WaitForStatus(static_cast<uint16_t>(port + 1), &status);
  expect(up, "the relay with the nick check starts");
  if (up) {
    expect(ProveAndRegister(lapses, 0x7f40000000000001ull, port, "Lapses", master_secret), "a proved player registers");
    expect(ListAnswered(lapses), "a proved player gets the room list");
    move_on(601);
    expect(!ListAnswered(lapses), "without a drain a proof that is not renewed runs out");
    expect(ProveAndRegister(stays, 0x7f40000000000002ull, port, "Stays", master_secret), "a second player registers");
    const std::string key = ReadFirstLine(dir / "relay_admin.key");
    expect(Panel(static_cast<uint16_t>(port + 1), "POST", "/drain?key=" + key, nullptr).find(" 200 ") !=
               std::string::npos,
           "drain is accepted");
    std::this_thread::sleep_for(std::chrono::milliseconds(1600));
    move_on(500);
    move_on(500);
    expect(ListAnswered(stays), "a draining relay keeps its player past the proof's time");
  }
  std::raise(SIGTERM);
  relay.join();
  std::error_code ec;
  fs::remove_all(dir, ec);
  return failed ? 1 : 0;
}
#endif

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1 && std::string(argv[1]) == "--ordinary-stop") std::_Exit(OrdinaryStop());
#ifdef LARECOMP_RELAY_TESTING
  if (argc > 1 && std::string(argv[1]) == "--drain-admission") std::_Exit(DrainAdmission());
#endif
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  g_service_wait_budget = http::Clock::now() + std::chrono::seconds(60);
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

#ifdef LARECOMP_SERVER_VERSION
  check(std::string(kServerVersion) == LARECOMP_SERVER_VERSION, "version macro is compiled in");
#else
  check(std::string(kServerVersion) == "unknown", "version is unknown when not defined");
#endif
  check(GateHttpRequest("GET", "/status", htonl(0x7f000001)) == HttpGate::kLoopback,
        "status is reachable from loopback");
  check(GateHttpRequest("GET", "/status", htonl(0x0a000001)) == HttpGate::kNotFound &&
            GateHttpRequest("GET", "/", htonl(0x0a000001)) == HttpGate::kNotFound &&
            GateHttpRequest("GET", "/api/state", htonl(0x0a000001)) == HttpGate::kNotFound &&
            GateHttpRequest("GET", "/api/ban", htonl(0x0a000001)) == HttpGate::kNotFound &&
            GateHttpRequest("POST", "/drain", htonl(0x0a000001)) == HttpGate::kNotFound,
        "dashboard, API, status and drain are loopback only");
  check(GateHttpRequest("GET", "/mods/manifest", htonl(0x0a000001)) == HttpGate::kPublicMod &&
            GateHttpRequest("GET", "/mods/file/mod/a.bin", htonl(0x0a000001)) == HttpGate::kPublicMod,
        "mods stay public");

  const auto unique = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  const fs::path root = fs::temp_directory_path() / ("larecomp_relay_service_" + unique);
  const fs::path data_dir = root / "data";
  const fs::path mods_dir = root / "shared-mods";
  fs::create_directories(data_dir / "mods" / "testmod");
  fs::create_directories(mods_dir / "testmod");
  fs::create_directories(mods_dir / "bigmod");
  {
    std::ofstream(mods_dir / "testmod" / "payload.bin", std::ios::binary) << "hello";
    std::ofstream big(mods_dir / "bigmod" / "big.bin", std::ios::binary);
    const std::string block(1 << 20, 'b');
    for (int i = 0; i < 8; ++i) big.write(block.data(), static_cast<std::streamsize>(block.size()));
    WriteFile(data_dir / "relay_bans.txt", "192.0.2.7\n# comment\nnot-an-ip\n");
    WriteFile(data_dir / "server.toml",
              "name = \"Lifecycle Test\"\n"
              "mods_dir = \"" + mods_dir.generic_string() + "\"\n"
              "public_http_port = 45678\n"
              "max_peers_per_ip = 2\n"
              "limit_peer_pps = 2\n"
              "identity_master_key = \"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"\n");
  }
  {
    std::unordered_set<uint32_t> bans;
    check(LoadBansFile((data_dir / "relay_bans.txt").string(), bans) && bans.size() == 1 &&
              bans.count(htonl(0xC0000207u)) == 1,
          "ban file loader reads addresses and skips junk");
    check(LoadBansFile((root / "missing-bans.txt").string(), bans) && bans.empty(),
          "missing ban file loads as empty");
  }
  const uint16_t port = PickPortPair();
  check(port != 0, "found a loopback port pair");
  if (!port) return 1;
  g_identity_reload_ms.store(120);

  const fs::path log_path = root / "relay.log";
  TestLogCapture capture(log_path);
  check(capture.good(), "capture relay log");

  std::vector<std::string> arg_text = {
      "larecomp_relay_server", "--bind", "127.0.0.1", "--port", std::to_string(port),
      "--data-dir", data_dir.string()};
  std::vector<char*> args;
  for (auto& s : arg_text) args.push_back(s.data());
  std::atomic<int> relay_rc{-1};
  std::thread relay([&] { relay_rc = larecomp_relay_program_main(static_cast<int>(args.size()), args.data()); });
  const uint16_t http_port = static_cast<uint16_t>(port + 1);

  std::string status;
  check(WaitForStatus(http_port, &status), "/status answers on loopback");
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
  check(status.find("\"search_routing\":\"all\"") != std::string::npos,
        "/status reports all search routing by default");
  {
    long long visits = -1, bpeer = -1, bdisc = -1, bunans = -1;
    check(HasIntField(status, "bcast_peer_visits", &visits) && visits == 0,
          "/status reports zero broadcast peer visits on a plain start");
    check(HasIntField(status, "budget_drop_peer", &bpeer) && bpeer == 0 &&
              HasIntField(status, "budget_drop_discovery", &bdisc) && bdisc == 0 &&
              HasIntField(status, "budget_drop_unanswered", &bunans) && bunans == 0,
          "/status reports zero budget drops on a plain start");
  }
  check(status.find("\"draining\":false") != std::string::npos, "/status reports draining false");
  check(status.find("\"drain_keeps_proofs\":true") != std::string::npos,
        "/status says a drain keeps the proofs");
  {
    std::string denied;
    check(HttpRequest(http_port,
                      "POST /drain HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\n\r\n",
                      &denied) &&
              denied.find(" 403 ") != std::string::npos,
          "POST /drain without the admin key is refused");
    std::string wrong;
    check(HttpRequest(http_port,
                      "POST /drain?key=wrong HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\n\r\n",
                      &wrong) &&
              wrong.find(" 403 ") != std::string::npos,
          "POST /drain with a wrong admin key is refused");
  }

  check(fs::exists(data_dir / "relay_state.txt"), "state file lives in the data directory");
  const fs::path admin_key_path = data_dir / "relay_admin.key";
  check(fs::exists(admin_key_path), "admin key lives in the data directory");
  const std::string admin_key = ReadFirstLine(admin_key_path);
  check(admin_key.size() == 32, "admin key is readable from the data directory");
  const std::string manifest = GetHttp(http_port, "/mods/manifest");
  check(manifest.find(" 200 ") != std::string::npos &&
            manifest.find("mod\ttestmod\t0\t1\t5\n") != std::string::npos,
        "mods_dir outside the data directory is served");

  // public_http_port and the nick check flag are announced in details.
  {
    larecomp::browser::DetailsMsg details{};
    check(ServiceDetailsAnswered(port, 11, &details), "relay answers a details query");
    check(details.token == 11 && details.http_port == 45678, "public_http_port is announced");
    check((details.flags & larecomp::identity::kRelayVerifiedNicks) != 0,
          "details advertise the nick check");
    check(std::string(details.name) == "Lifecycle Test", "details carry the server name");
  }

  // Bans loaded from the data directory and saved on admin commands.
  {
    std::string state_http;
    check(WaitForBody(http_port, "/api/state?key=" + admin_key, "\"banned\":[\"192.0.2.7\"]", &state_http),
          "bans are loaded at start");
    const std::string ban_reply = PostAdmin(http_port, "/api/ban?key=" + admin_key + "&ip=192.0.2.8");
    check(ban_reply.find(" 200 ") != std::string::npos, "ban API accepts a loopback command");
    std::this_thread::sleep_for(std::chrono::milliseconds(350));
    bool saved = false;
    for (int i = 0; i < 80 && !saved; ++i) {
      std::ifstream in(data_dir / "relay_bans.txt");
      std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      in.close();  // an open file cannot be replaced on Windows
      saved = text.find("192.0.2.7\n") != std::string::npos && text.find("192.0.2.8\n") != std::string::npos;
      if (!saved) std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    check(saved, "new bans are saved in the data directory");
    const std::string unban_reply = PostAdmin(http_port, "/api/unban?key=" + admin_key + "&ip=192.0.2.7");
    check(unban_reply.find(" 200 ") != std::string::npos, "unban API accepts");
    std::this_thread::sleep_for(std::chrono::milliseconds(350));
    saved = false;
    for (int i = 0; i < 80 && !saved; ++i) {
      std::ifstream in(data_dir / "relay_bans.txt");
      std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      in.close();  // an open file cannot be replaced on Windows
      saved = text.find("192.0.2.7\n") == std::string::npos && text.find("192.0.2.8\n") != std::string::npos;
      if (!saved) std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    check(saved, "unbans are saved in the data directory");
  }

#ifdef LARECOMP_RELAY_TESTING
  // An exception while handling one packet is logged and the relay keeps going.
  {
    g_test_packet_hook = [](uint8_t) {
      g_test_packet_hook = nullptr;
      throw std::runtime_error("packet boom");
    };
    larecomp::browser::DetailsMsg details{};
    check(!ServiceDetails(port, 12, &details), "throwing packet is dropped");
    check(ServiceDetailsAnswered(port, 13, &details) && details.token == 13,
          "relay keeps handling packets after a packet exception");
  }
  // An exception in a helper thread is logged and the relay keeps going.
  {
    g_test_mods_hook = [] {
      g_test_mods_hook = nullptr;
      throw std::runtime_error("mods boom");
    };
    {
      std::lock_guard<std::mutex> lk(g_mods_wake_mtx);
      g_mods_dirty = true;
    }
    g_mods_wake.notify_one();
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    std::string s;
    check(WaitForStatus(http_port, &s), "relay stays up after a helper thread exception");
  }
  {
    g_test_http_hook = [] {
      g_test_http_hook = nullptr;
      throw std::runtime_error("http boom");
    };
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    std::string s;
    check(WaitForStatus(http_port, &s), "relay still answers after an HTTP loop exception");
  }
  {
    ServicePeer existing;
    check(existing.Register(0x9100000000000000ull, port, "Existing"),
          "existing peer registers before rollback");
    g_test_peer_hook = [] {
      g_test_peer_hook = nullptr;
      throw std::runtime_error("peer boom");
    };
    uint32_t vip = 0;
    check(!ServiceRegisterPeer(port, 0x9100000000000001ull, "Rollback", &vip, 800, false, true),
          "peer creation exception stops the registration");
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    std::string s;
    check(WaitForStatus(http_port, &s) && s.find("\"peers\":1") != std::string::npos,
          "failed peer creation leaves only the existing peer");
    ServicePeer second;
    check(second.Register(0x9100000000000002ull, port, "Second"),
          "second peer registers up to the address cap");
    uint32_t vip3 = 0;
    check(!ServiceRegisterPeer(port, 0x9100000000000003ull, "Third", &vip3, 900, false, true),
          "address peer cap still counts the rolled-back peer");
    existing.Unregister();
    second.Unregister();
    bool left = false;
    const http::Deadline left_deadline = ServiceWaitDeadline(5000);
    while (!left && http::Clock::now() < left_deadline) {
      std::string st;
      if (WaitForStatusUntil(http_port, &st, left_deadline) && st.find("\"peers\":0") != std::string::npos)
        left = true;
      else
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    check(left, "peers leave after the rollback test");
  }
#endif

  // A malformed or half-written server.toml on reload keeps the last good settings.
  auto check_details = [&](const char* expected_name, bool verified, const char* what) {
    larecomp::browser::DetailsMsg details{};
    const bool ok = ServiceDetailsAnswered(port, 21, &details);
    check(ok && std::string(details.name) == expected_name && details.http_port == 45678 &&
              ((details.flags & larecomp::identity::kRelayVerifiedNicks) != 0) == verified,
          what);
  };
  WriteFile(data_dir / "server.toml", "name = \"Half");
  std::this_thread::sleep_for(std::chrono::milliseconds(1200));
  check_details("Lifecycle Test", true, "malformed server.toml keeps the last good settings");
  {
    const std::string name_reply = PostAdmin(http_port, "/api/name?key=" + admin_key + "&name=Bad");
    check(name_reply.find(" 500 ") != std::string::npos,
          "/api/name reports failure while server.toml is bad");
  }
  WriteFile(data_dir / "server.toml",
            "name = \"Wrong Key\"\nidentity_master_key = \"zzzz\"\npublic_http_port = 1\n");
  std::this_thread::sleep_for(std::chrono::milliseconds(1200));
  check_details("Lifecycle Test", true, "invalid identity_master_key keeps the last good settings");
  WriteFile(data_dir / "server.toml", "name = \"No Key\"\n");
  std::this_thread::sleep_for(std::chrono::milliseconds(1200));
  check_details("No Key", true, "missing identity_master_key keeps the nick check on and applies other fields");
  WriteFile(data_dir / "server.toml", "");
  std::this_thread::sleep_for(std::chrono::milliseconds(1200));
  check_details("No Key", true, "empty server.toml keeps the last good settings");

  // Switching the check off needs an explicit empty key and is logged loudly.
  WriteFile(data_dir / "server.toml", "name = \"Check Off\"\nidentity_master_key = \"\"\n");
  bool check_off = false;
  for (int i = 0; i < 80 && !check_off; ++i) {
    larecomp::browser::DetailsMsg details{};
    if (ServiceDetails(port, 22, &details) && std::string(details.name) == "Check Off" &&
        (details.flags & larecomp::identity::kRelayVerifiedNicks) == 0)
      check_off = true;
    else
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  check(check_off, "explicit empty identity_master_key switches the nick check off");
  // A half-written file after a valid reload still keeps the good settings.
  WriteFile(data_dir / "server.toml", "name = \"Check Off\"\nidentity_master_key = \"");
  std::this_thread::sleep_for(std::chrono::milliseconds(1200));
  {
    larecomp::browser::DetailsMsg details{};
    check(ServiceDetailsAnswered(port, 23, &details) && std::string(details.name) == "Check Off" &&
              (details.flags & larecomp::identity::kRelayVerifiedNicks) == 0,
          "malformed reload after disabling keeps the last good settings");
  }
  // Final config: enough address cap for the peer-scan test and a copy budget
  // low enough that two broadcasts exhaust it.
  WriteFile(data_dir / "server.toml",
            "name = \"Check Off\"\nidentity_master_key = \"\"\n"
            "max_peers_per_ip = 600\nlimit_peer_pps = 2\n");
  std::this_thread::sleep_for(std::chrono::milliseconds(1200));
  check_details("Check Off", false, "final test config settles");
#ifdef LARECOMP_RELAY_TESTING
  {
    ServicePeer a, b, c;
    check(a.Register(0x9300000000000001ull, port, "RoomA") &&
              b.Register(0x9300000000000002ull, port, "RoomB") &&
              c.Register(0x9300000000000003ull, port, "RoomC"),
          "three peers register for the in-room broadcast test");
    a.SetNonblocking();
    b.SetNonblocking();
    c.SetNonblocking();
    auto wait_delivery = [&](ServicePeer& from, ServicePeer& to, uint32_t token) {
      if (!from.SendUnicast(to.vip, 1002, token)) return false;
      for (int i = 0; i < 200; ++i) {
        if (to.DrainDeliveries(from.vip, 1002) >= 1) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      return false;
    };
    check(wait_delivery(a, b, 1) && wait_delivery(b, a, 2) && wait_delivery(b, c, 3) &&
              wait_delivery(c, b, 4),
          "two-way unicasts merge the three peers into one room");
    g_test_bcast_peer_visits.store(0);
    check(a.SendBroadcast(1002, 99), "room sender broadcasts with one token left");
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    check(g_test_bcast_peer_visits.load() >= 3, "failed remaining charge scanned the room");
    check(b.DrainDeliveries(a.vip, 1002) == 0 && c.DrainDeliveries(a.vip, 1002) == 0,
          "room broadcast whose remaining charge fails is not delivered");
    const uint64_t scans_after_fail = g_test_bcast_peer_visits.load();
    check(a.SendBroadcast(1002, 100), "room sender broadcasts again with negative budget");
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    check(g_test_bcast_peer_visits.load() == scans_after_fail,
          "failed remaining charge debt blocks the next broadcast scan");
    a.Unregister();
    b.Unregister();
    c.Unregister();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  {
    constexpr int kSpectators = 500;
    std::vector<std::unique_ptr<ServicePeer>> peers;
    bool ok = true;
    auto flooder = std::make_unique<ServicePeer>();
    if (!flooder->Register(0x9200000000000000ull, port, "Flooder")) ok = false;
    peers.push_back(std::move(flooder));
    for (int i = 1; ok && i <= kSpectators; ++i) {
      auto p = std::make_unique<ServicePeer>();
      char tag[16];
      std::snprintf(tag, sizeof(tag), "Watch%d", i);
      if (!p->Register(0x9200000000000000ull + static_cast<uint64_t>(i), port, tag)) {
        ok = false;
        break;
      }
      peers.push_back(std::move(p));
    }
    check(ok && peers.size() == 1 + kSpectators,
          "501 peers register for the broadcast scan test");
    if (ok && peers.size() == 1 + kSpectators) {
      g_test_bcast_peer_visits.store(0);
      ServicePeer& sender = *peers[0];
      // An isolated peer's room is only itself: each broadcast walks one peer,
      // not the whole relay's peer list.
      const uint64_t expected = 2;
      check(sender.SendBroadcast(1002, 1) && sender.SendBroadcast(1002, 2),
            "flooder sends two allowed broadcasts");
      bool scanned = false;
      for (int i = 0; i < 200 && !scanned; ++i) {
        if (g_test_bcast_peer_visits.load() >= expected) {
          scanned = true;
          break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      check(scanned && g_test_bcast_peer_visits.load() <= expected,
            "allowed broadcasts scan only the sender's room");
      const uint64_t before_dropped = g_test_bcast_peer_visits.load();
      for (int i = 0; i < 10; ++i) sender.SendBroadcast(1002, static_cast<uint32_t>(3 + i));
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
      check(g_test_bcast_peer_visits.load() == before_dropped,
            "over-budget broadcasts are dropped before scanning peers");
    }
    for (auto& p : peers) p->Unregister();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  {
    // A room broadcast scans only that room, even with many peers outside it.
    constexpr int kOutsiders = 24;
    ServicePeer a, b, c;
    std::vector<std::unique_ptr<ServicePeer>> outsiders;
    bool registered = a.Register(0x9100000000000001ull, port, "RoomA") &&
                      b.Register(0x9100000000000002ull, port, "RoomB") &&
                      c.Register(0x9100000000000003ull, port, "RoomC");
    for (int i = 0; registered && i < kOutsiders; ++i) {
      auto p = std::make_unique<ServicePeer>();
      char tag[16];
      std::snprintf(tag, sizeof(tag), "Stand%d", i);
      if (!p->Register(0x9100000000000100ull + static_cast<uint64_t>(i), port, tag)) {
        registered = false;
        break;
      }
      p->SetNonblocking();
      outsiders.push_back(std::move(p));
    }
    check(registered && outsiders.size() == kOutsiders,
          "registered a room of 3 and 24 isolated peers");
    if (registered && outsiders.size() == kOutsiders) {
      a.SetNonblocking();
      b.SetNonblocking();
      c.SetNonblocking();
      auto wait_delivery = [&](ServicePeer& from, ServicePeer& to, uint32_t token) {
        if (!from.SendUnicast(to.vip, 1002, token)) return false;
        for (int i = 0; i < 200; ++i) {
          if (to.DrainDeliveries(from.vip, 1002) >= 1) return true;
          std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
      };
      check(wait_delivery(a, b, 1) && wait_delivery(b, a, 2) && wait_delivery(b, c, 3) &&
                wait_delivery(c, b, 4),
            "two-way unicasts merge the three peers into their room");
      std::this_thread::sleep_for(std::chrono::milliseconds(700));  // refill the sender budget
      g_test_bcast_peer_visits.store(0);
      check(a.SendBroadcast(1003, 21), "room peer broadcasts with outsiders present");
      int got_b = 0, got_c = 0;
      for (int i = 0; i < 200 && (got_b == 0 || got_c == 0); ++i) {
        got_b += b.DrainDeliveries(a.vip, 1003);
        got_c += c.DrainDeliveries(a.vip, 1003);
        if (got_b == 0 || got_c == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      got_b += b.DrainDeliveries(a.vip, 1003);
      got_c += c.DrainDeliveries(a.vip, 1003);
      int outsider_got = 0;
      for (auto& p : outsiders) outsider_got += p->DrainDeliveries(a.vip, 1003);
      const uint64_t scans = g_test_bcast_peer_visits.load();
      check(scans > 0 && scans <= 3,
            "one in-room broadcast scans at most its room size (3), not all peers");
      check(got_b == 1 && got_c == 1, "in-room broadcast reaches both room members once");
      check(outsider_got == 0, "in-room broadcast reaches no peer outside the room");
    }
    for (auto& p : outsiders) p->Unregister();
    a.Unregister();
    b.Unregister();
    c.Unregister();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  {
    // A discovery-port answer (lan_reach) still lets the pair exchange
    // broadcasts without playing in the same room.
    ServicePeer host, finder;
    check(host.Register(0x9000000000000001ull, port, "Host") &&
              finder.Register(0x9000000000000002ull, port, "Finder"),
          "two peers register for the discovery-reply reach test");
    host.SetNonblocking();
    finder.SetNonblocking();
    check(finder.SendUnicast(host.vip, 1001, 5), "finder sends a discovery-port answer");
    int got_reply = 0;
    for (int i = 0; i < 200 && got_reply == 0; ++i) {
      got_reply += host.DrainDeliveries(finder.vip, 1001);
      if (got_reply == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    check(got_reply == 1, "host received the discovery-port unicast");
    check(host.SendBroadcast(1003, 6), "host broadcasts after the discovery-port answer");
    int got_finder = 0;
    for (int i = 0; i < 200 && got_finder == 0; ++i) {
      got_finder += finder.DrainDeliveries(host.vip, 1003);
      if (got_finder == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    check(got_finder == 1, "lan_reach delivers the host broadcast outside the room");
    check(finder.SendBroadcast(1003, 7), "finder broadcasts after the discovery-port answer");
    int got_host = 0;
    for (int i = 0; i < 200 && got_host == 0; ++i) {
      got_host += host.DrainDeliveries(finder.vip, 1003);
      if (got_host == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    check(got_host == 1, "lan_reach delivers the finder broadcast outside the room");
    host.Unregister();
    finder.Unregister();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  {
    // A one-way game unicast gives the receiver's broadcasts reach to that
    // sender (bcast_reach) without merging their rooms.
    ServicePeer sender, receiver;
    check(sender.Register(0x8f00000000000001ull, port, "Sender") &&
              receiver.Register(0x8f00000000000002ull, port, "Receiver"),
          "two peers register for the one-way broadcast reach test");
    sender.SetNonblocking();
    receiver.SetNonblocking();
    check(sender.SendUnicast(receiver.vip, 1002, 8), "one-way game unicast to the receiver");
    int got_one_way = 0;
    for (int i = 0; i < 200 && got_one_way == 0; ++i) {
      got_one_way += receiver.DrainDeliveries(sender.vip, 1002);
      if (got_one_way == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    check(got_one_way == 1, "receiver got the one-way unicast");
    check(receiver.SendBroadcast(1003, 9), "receiver broadcasts after the one-way unicast");
    int got_sender = 0;
    for (int i = 0; i < 200 && got_sender == 0; ++i) {
      got_sender += sender.DrainDeliveries(receiver.vip, 1003);
      if (got_sender == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    check(got_sender == 1, "bcast_reach delivers the receiver's broadcast to the sender");
    check(sender.SendBroadcast(1004, 10), "sender broadcasts without a reverse unicast");
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    check(receiver.DrainDeliveries(sender.vip, 1004) == 0,
          "bcast_reach is one-way: the sender's broadcast does not reach the receiver");
    sender.Unregister();
    receiver.Unregister();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  {
    // LAN searches in "hosts" routing reach hosts that answer them, never
    // plain peers, and a host keeps its slot through a short grace.
    WriteFile(data_dir / "server.toml",
              "name = \"Check Off\"\nidentity_master_key = \"\"\n"
              "max_peers_per_ip = 600\nlimit_peer_pps = 5000\n"
              "limit_discovery_pps = 50\nlimit_unanswered_pps = 200\n"
              "search_routing = \"hosts\"\n");
    bool hosts_mode = false;
    for (int i = 0; i < 100 && !hosts_mode; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      std::lock_guard<std::mutex> lk(g_ident_mtx);
      hosts_mode = g_ident.search_routing == SearchRouting::kHosts &&
                   g_ident.limit_peer_pps == 5000;
    }
    check(hosts_mode, "hosts search routing setting reloads");
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    g_test_host_grace_ms.store(300);
    g_test_recompute_ms.store(50);
    ServicePeer host1, host2, plain1, plain2, sender, sender2;
    check(host1.Register(0x8e00000000000001ull, port, "HostOne", 2000, true) &&
              host2.Register(0x8e00000000000002ull, port, "HostTwo", 2000, true) &&
              plain1.Register(0x8e00000000000003ull, port, "PlainOne") &&
              plain2.Register(0x8e00000000000004ull, port, "PlainTwo") &&
              sender.Register(0x8e00000000000005ull, port, "Searcher"),
          "registered two hosts and three plain peers for the search test");
    for (ServicePeer* p : {&host1, &host2, &plain1, &plain2, &sender}) p->SetNonblocking();
    check(sender.SendBroadcast(1001, 51), "plain peer sends a LAN search");
    int host1_got = 0, host2_got = 0;
    for (int i = 0; i < 200 && (host1_got == 0 || host2_got == 0); ++i) {
      host1_got += host1.DrainDeliveries(sender.vip, 1001);
      host2_got += host2.DrainDeliveries(sender.vip, 1001);
      if (host1_got == 0 || host2_got == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    host1_got += host1.DrainDeliveries(sender.vip, 1001);
    host2_got += host2.DrainDeliveries(sender.vip, 1001);
    const int plain1_got = plain1.DrainDeliveries(sender.vip, 1001);
    const int plain2_got = plain2.DrainDeliveries(sender.vip, 1001);
    check(host1_got == 1 && host2_got == 1, "a LAN search reaches every host once");
    check(plain1_got == 0 && plain2_got == 0, "a LAN search reaches no plain peer");

    check(host1.SetHost(false), "host can re-register as a guest");
    check(sender2.Register(0x8e00000000000006ull, port, "Searcher2"),
          "second searcher registers");
    sender2.SetNonblocking();
    check(sender2.SendBroadcast(1001, 52), "second searcher sends a LAN search");
    int host2_got2 = 0;
    for (int i = 0; i < 200 && host2_got2 == 0; ++i) {
      host2_got2 += host2.DrainDeliveries(sender2.vip, 1001);
      if (host2_got2 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    int host1_grace = 0;
    for (int i = 0; i < 200 && host1_grace == 0; ++i) {
      host1_grace += host1.DrainDeliveries(sender2.vip, 1001);
      if (host1_grace == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    check(host2_got2 == 1, "the remaining host receives the search");
    check(host1_grace == 1, "a host stays in the search list during the grace after is_host=0");
    // Advance the relay clock: total 350 ms past the first stray heartbeat,
    // only 150 ms past a second one. A refreshed grace would still hold it.
    g_test_now_offset_ms.fetch_add(200, std::memory_order_relaxed);
    check(host1.SetHost(false), "second stray is_host=0 heartbeat does not refresh the grace");
    g_test_now_offset_ms.fetch_add(150, std::memory_order_relaxed);
    ServicePeer sender3;
    check(sender3.Register(0x8e00000000000007ull, port, "Searcher3"),
          "third searcher registers");
    sender3.SetNonblocking();
    check(sender3.SendBroadcast(1001, 53), "third searcher sends a LAN search after the grace");
    int host2_got3 = 0;
    for (int i = 0; i < 200 && host2_got3 == 0; ++i) {
      host2_got3 += host2.DrainDeliveries(sender3.vip, 1001);
      if (host2_got3 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    check(host2_got3 == 1, "remaining host still receives after the grace");
    check(host1.DrainDeliveries(sender3.vip, 1001) == 0,
          "a peer that became a guest stops receiving LAN searches after the grace");
    sender3.Unregister();
    g_test_host_grace_ms.store(15000);
    g_test_recompute_ms.store(250);
    for (ServicePeer* p : {&host1, &host2, &plain1, &plain2, &sender, &sender2}) p->Unregister();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  {
    auto StatusField = [&](const char* key) -> long long {
      const std::string body = HttpBody(GetHttp(http_port, "/status"));
      long long value = -1;
      return HasIntField(body, key, &value) ? value : -1;
    };
    const long long visits0 = StatusField("bcast_peer_visits");
    const long long peer0 = StatusField("budget_drop_peer");
    const long long disc0 = StatusField("budget_drop_discovery");
    const long long unans0 = StatusField("budget_drop_unanswered");
    check(visits0 > 0, "/status exposes broadcast peer visits");
    check(peer0 > 0, "/status counts peer budget drops");
    check(disc0 == 0 && unans0 == 0, "/status shows zero discovery and unanswered drops before testing them");

    WriteFile(data_dir / "server.toml",
              "name = \"Check Off\"\nidentity_master_key = \"\"\n"
              "max_peers_per_ip = 600\nlimit_peer_pps = 5000\n"
              "limit_discovery_pps = 2\nlimit_unanswered_pps = 1\n");
    bool limits_applied = false;
    for (int i = 0; i < 100 && !limits_applied; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      std::lock_guard<std::mutex> lk(g_ident_mtx);
      limits_applied = g_ident.limit_discovery_pps == 2 && g_ident.limit_unanswered_pps == 1;
    }
    check(limits_applied, "counter test config reloads");
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    check(HttpBody(GetHttp(http_port, "/status")).find("\"search_routing\":\"all\"") !=
              std::string::npos,
          "config without search_routing runs in all routing");

    ServicePeer searcher, unicast_sender, unicast_target;
    check(searcher.Register(0x8d00000000000001ull, port, "CounterSearch") &&
              unicast_sender.Register(0x8d00000000000002ull, port, "CounterOneWay") &&
              unicast_target.Register(0x8d00000000000003ull, port, "CounterTarget"),
          "counter test peers register");
    check(searcher.SendBroadcast(1001, 61) && searcher.SendBroadcast(1001, 62) &&
              searcher.SendBroadcast(1001, 63),
          "three discovery broadcasts over the discovery limit");
    check(unicast_sender.SendUnicast(unicast_target.vip, 1002, 64) &&
              unicast_sender.SendUnicast(unicast_target.vip, 1002, 65),
          "two one-way unicasts over the unanswered limit");
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    const long long peer1 = StatusField("budget_drop_peer");
    const long long disc1 = StatusField("budget_drop_discovery");
    const long long unans1 = StatusField("budget_drop_unanswered");
    check(disc1 > disc0, "/status counts discovery budget drops");
    check(unans1 > unans0, "/status counts unanswered budget drops");
    check(peer1 == peer0, "discovery and unanswered drops do not charge the peer class");
    check(StatusField("bcast_peer_visits") >= visits0, "/status keeps broadcast peer visits monotonic");
    searcher.Unregister();
    unicast_sender.Unregister();
    unicast_target.Unregister();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  {
    auto SetConfig = [&](const char* routing) -> bool {
      const SearchRouting want = !routing || std::strcmp(routing, "all") == 0
                                     ? SearchRouting::kAll
                                     : (std::strcmp(routing, "hosts") == 0
                                            ? SearchRouting::kHosts
                                            : SearchRouting::kShadow);
      std::string toml = "name = \"Check Off\"\nidentity_master_key = \"\"\n"
                         "max_peers_per_ip = 600\nlimit_peer_pps = 5000\n"
                         "limit_discovery_pps = 50\nlimit_unanswered_pps = 200\n";
      if (routing) toml += std::string("search_routing = \"") + routing + "\"\n";
      WriteFile(data_dir / "server.toml", toml);
      bool ok = false;
      for (int i = 0; i < 100 && !ok; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        std::lock_guard<std::mutex> lk(g_ident_mtx);
        ok = g_ident.search_routing == want && g_ident.limit_peer_pps == 5000;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(40));
      return ok;
    };
    auto StatusField = [&](const char* key) -> long long {
      const std::string body = HttpBody(GetHttp(http_port, "/status"));
      long long value = -1;
      return HasIntField(body, key, &value) ? value : -1;
    };
    auto WaitRemoved = [&](uint64_t sid, int max_ms = 3000) -> bool {
      for (int i = 0; i < max_ms; ++i) {
        if (g_test_last_removed_sid.load() == sid) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      return false;
    };
    auto Leave = [&](ServicePeer& p) {
      p.Unregister();
      check(WaitRemoved(p.sid), "peer removal completes");
    };
    auto WaitDeliver = [&](ServicePeer& to, uint32_t from_vip, uint16_t port, int want,
                           int max_ms = 1000) -> int {
      int got = 0;
      for (int i = 0; i < max_ms && got < want; ++i) {
        got += to.DrainDeliveries(from_vip, port);
        if (got < want) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      return got;
    };
    auto TwoWay = [&](ServicePeer& x, ServicePeer& y, uint32_t token) -> bool {
      if (!x.SendUnicast(y.vip, 1002, token)) return false;
      if (WaitDeliver(y, x.vip, 1002, 1) < 1) return false;
      if (!y.SendUnicast(x.vip, 1002, token + 1)) return false;
      if (WaitDeliver(x, y.vip, 1002, 1) < 1) return false;
      return true;
    };
    auto WaitRecompute = [&](uint64_t after, int64_t since_ms, int max_ms = 800) -> bool {
      for (int i = 0; i < max_ms; ++i) {
        if (g_test_recompute_count.load() > after &&
            g_test_last_recompute_ms.load() >= since_ms)
          return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      return false;
    };
    check(g_test_recompute_ms.load() == kRoomRecomputeMs &&
              g_test_host_grace_ms.load() == kHostGraceMs &&
              g_test_link_ttl_ms.load() == kLinkTtlMs &&
              g_test_lan_reach_ms.load() == kLanReachMs &&
              g_test_session_timeout_ms.load() == static_cast<int64_t>(kSessionTimeoutSec) * 1000 &&
              g_test_kick_cooldown_ms.load() == kKickCooldownMs &&
              g_test_shadow_log_ms.load() == kShadowLogMs,
          "test timers start from the production constants");
    check(g_test_index_errors.load() == 0, "routing indices start consistent");

    // Removing search_routing returns a running relay to all, and all still
    // sends a LAN search to plain peers as well.
    check(SetConfig("hosts"), "hosts setting reloads before the omitted-key test");
    check(SetConfig(nullptr), "omitted search_routing reloads back to all");
    check(HttpBody(GetHttp(http_port, "/status")).find("\"search_routing\":\"all\"") !=
              std::string::npos,
          "reload without search_routing reports all routing");
    {
      ServicePeer host, plain, sender;
      check(host.Register(0x7a00000000000001ull, port, "AllHost", 2000, true) &&
                plain.Register(0x7a00000000000002ull, port, "AllPlain") &&
                sender.Register(0x7a00000000000003ull, port, "AllSender"),
            "all-routing peers register");
      host.SetNonblocking();
      plain.SetNonblocking();
      sender.SetNonblocking();
      check(sender.SendBroadcast(1001, 1), "plain peer sends a search in all routing");
      check(WaitDeliver(host, sender.vip, 1001, 1) == 1 &&
                WaitDeliver(plain, sender.vip, 1001, 1) == 1,
            "all routing sends a search to hosts and plain peers");
      Leave(sender);
      Leave(plain);
      Leave(host);
      check(g_test_index_errors.load() == 0, "all-routing peers leave without index errors");
    }

    // M1: a room merged by the second-direction unicast is reachable at once,
    // before any 250 ms recompute; two rooms of two merge as well.
    g_test_recompute_ms.store(5000);
    {
      ServicePeer a, b, c, d;
      check(a.Register(0x7b00000000000001ull, port, "MergeA") &&
                b.Register(0x7b00000000000002ull, port, "MergeB") &&
                c.Register(0x7b00000000000003ull, port, "MergeC") &&
                d.Register(0x7b00000000000004ull, port, "MergeD"),
            "four peers register for the immediate merge test");
      for (ServicePeer* p : {&a, &b, &c, &d}) p->SetNonblocking();
      check(TwoWay(a, b, 10) && TwoWay(c, d, 20), "two rooms of two form");
      check(TwoWay(b, c, 30), "a second-direction unicast merges the two rooms");
      g_test_bcast_peer_visits.store(0);
      check(a.SendBroadcast(1002, 40), "merged room broadcasts immediately with no recompute sleep");
      check(WaitDeliver(b, a.vip, 1002, 1) == 1 && WaitDeliver(c, a.vip, 1002, 1) == 1 &&
                WaitDeliver(d, a.vip, 1002, 1) == 1,
            "merged room broadcast reaches all four members at once");
      check(g_test_bcast_peer_visits.load() == 4,
            "merged room broadcast visits exactly four members, with no duplicate room");
      check(g_test_index_errors.load() == 0, "merge keeps room index exact before recompute");
      Leave(a);
      Leave(b);
      Leave(c);
      Leave(d);
    }
    g_test_recompute_ms.store(250);

    // M2: unregistering a host and a room member updates the indices at once.
    check(SetConfig("hosts"), "hosts routing for the removal tests");
    g_test_recompute_ms.store(5000);
    {
      ServicePeer host, plain, seeker, r1, r2, r3;
      check(host.Register(0x7c00000000000001ull, port, "DropHost", 2000, true) &&
                plain.Register(0x7c00000000000002ull, port, "DropPlain") &&
                seeker.Register(0x7c00000000000003ull, port, "DropSeeker"),
            "removal-test peers register");
      for (ServicePeer* p : {&host, &plain, &seeker}) p->SetNonblocking();
      check(seeker.SendBroadcast(1001, 50), "search before host removal");
      check(WaitDeliver(host, seeker.vip, 1001, 1) == 1,
            "search reaches host before removal under hosts routing");
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      check(plain.DrainDeliveries(seeker.vip, 1001) == 0,
            "hosts routing does not send the search to the plain peer");
      host.Unregister();
      check(WaitRemoved(host.sid), "host unregister is processed");
      check(seeker.SendBroadcast(1001, 51), "search immediately after host removal");
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
      check(host.DrainDeliveries(seeker.vip, 1001) == 0,
            "removed host does not receive the immediate search under hosts routing");
      check(plain.DrainDeliveries(seeker.vip, 1001) == 0,
            "non-host still receives nothing after host removal under hosts routing");
      check(g_test_index_errors.load() == 0,
            "host removal erases host_peers and room_members under hosts routing");
      Leave(seeker);
      Leave(plain);
      check(r1.Register(0x7c00000000000011ull, port, "DropR1") &&
                r2.Register(0x7c00000000000012ull, port, "DropR2") &&
                r3.Register(0x7c00000000000013ull, port, "DropR3"),
            "three room members register");
      for (ServicePeer* p : {&r1, &r2, &r3}) p->SetNonblocking();
      check(TwoWay(r1, r2, 60) && TwoWay(r2, r3, 70), "three-member room forms");
      r2.Unregister();
      check(WaitRemoved(r2.sid), "room member unregister is processed");
      g_test_bcast_peer_visits.store(0);
      check(r1.SendBroadcast(1002, 80), "room broadcasts immediately after member removal");
      check(WaitDeliver(r3, r1.vip, 1002, 1) == 1,
            "remaining room member receives the broadcast");
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
      check(r2.DrainDeliveries(r1.vip, 1002) == 0,
            "removed room member does not receive the broadcast");
      check(g_test_bcast_peer_visits.load() <= 2,
            "removal leaves the room scan bounded by the remaining members");
      check(g_test_index_errors.load() == 0, "room member removal erases room_members");
      Leave(r1);
      Leave(r3);
    }

    // M2: expiry sweep removes a host and then a room member cleanly.
    g_test_session_timeout_ms.store(500);
    {
      ServicePeer hx;
      check(hx.Register(0x7c00000000000021ull, port, "ExpireHost", 2000, true),
            "expiring host registers");
      check(WaitRemoved(hx.sid, 4000), "expiry sweep removes the host");
      check(g_test_index_errors.load() == 0,
            "expired host is gone from both indices under hosts routing");
      ServicePeer mx;
      check(mx.Register(0x7c00000000000022ull, port, "ExpireMember"),
            "expiring member registers");
      check(WaitRemoved(mx.sid, 4000), "expiry sweep removes the member");
      check(g_test_index_errors.load() == 0, "expired member is gone from room_members");
    }
    g_test_session_timeout_ms.store(15000);

    // M2: forced admin removal (kick) removes host and member cleanly.
    g_test_kick_cooldown_ms.store(0);
    {
      ServicePeer host, member;
      check(host.Register(0x7c00000000000031ull, port, "KickHost", 2000, true) &&
                member.Register(0x7c00000000000032ull, port, "KickMember"),
            "kick-test host and member register");
      host.SetNonblocking();
      member.SetNonblocking();
      check(TwoWay(host, member, 90), "kick-test host and member form a room");
      const uint64_t before = g_test_removed_count.load();
      const std::string kick =
          PostAdmin(http_port, "/api/kick?key=" + admin_key + "&ip=127.0.0.1");
      check(kick.find(" 200 ") != std::string::npos, "admin kick is accepted");
      bool removed = false;
      for (int i = 0; i < 500 && !removed; ++i) {
        removed = g_test_removed_count.load() >= before + 2;
        if (!removed) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      check(removed, "admin kick removes the host and member");
      check(g_test_index_errors.load() == 0, "forced removal leaves both indices clean");
      ServicePeer sender, plain, fresh_host;
      check(sender.Register(0x7c00000000000033ull, port, "KickSender") &&
                plain.Register(0x7c00000000000034ull, port, "KickPlain") &&
                fresh_host.Register(0x7c00000000000035ull, port, "KickFreshHost", 2000, true),
            "peers register immediately after forced removal");
      sender.SetNonblocking();
      plain.SetNonblocking();
      fresh_host.SetNonblocking();
      check(sender.SendBroadcast(1001, 91), "search immediately after forced removal");
      check(WaitDeliver(fresh_host, sender.vip, 1001, 1) == 1,
            "search after forced removal reaches a fresh host");
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      check(plain.DrainDeliveries(sender.vip, 1001) == 0,
            "search after forced removal does not reach the plain peer under hosts routing");
      Leave(sender);
      Leave(plain);
      Leave(fresh_host);
      check(g_test_index_errors.load() == 0, "fresh peers after forced removal leave clean");
    }
    g_test_kick_cooldown_ms.store(30000);
    g_test_recompute_ms.store(250);
    check(SetConfig("all"), "all routing restored after removal tests");

    // M3: lan_reach and bcast_reach expire and leave the nested maps.
    g_test_lan_reach_ms.store(2000);
    g_test_recompute_ms.store(50);
    {
      ServicePeer host, finder, sender, receiver;
      check(host.Register(0x7d00000000000001ull, port, "ReachHost") &&
                finder.Register(0x7d00000000000002ull, port, "ReachFinder") &&
                sender.Register(0x7d00000000000003ull, port, "ReachSender") &&
                receiver.Register(0x7d00000000000004ull, port, "ReachReceiver"),
            "reach-expiry peers register");
      for (ServicePeer* p : {&host, &finder, &sender, &receiver}) p->SetNonblocking();
      check(finder.SendUnicast(host.vip, 1001, 101), "discovery answer creates lan_reach");
      check(WaitDeliver(host, finder.vip, 1001, 1) == 1, "discovery answer reaches host");
      check(host.SendBroadcast(1003, 102), "lan_reach broadcast before expiry");
      check(WaitDeliver(finder, host.vip, 1003, 1) == 1, "lan_reach works before expiry");
      check(sender.SendUnicast(receiver.vip, 1002, 103), "one-way unicast creates bcast_reach");
      check(WaitDeliver(receiver, sender.vip, 1002, 1) == 1, "one-way unicast arrives");
      check(receiver.SendBroadcast(1003, 104), "bcast_reach broadcast before expiry");
      check(WaitDeliver(sender, receiver.vip, 1003, 1) == 1, "bcast_reach works before expiry");
      const uint64_t reach_rc = g_test_recompute_count.load();
      const int64_t reach_since = NowMs();
      check(host.SendBroadcast(1003, 105), "reach test wakes the relay before expiry");
      check(WaitDeliver(finder, host.vip, 1003, 1) == 1, "wake broadcast arrives before expiry");
      check(WaitRecompute(reach_rc, reach_since), "reach test recompute runs while pairs are live");
      const int64_t reach_with = g_test_reach_entries.load();
      check(reach_with >= 3, "reach pairs are stored in the nested maps before expiry");
      g_test_now_offset_ms.fetch_add(2050, std::memory_order_relaxed);
      const uint64_t expire_rc = g_test_recompute_count.load();
      const int64_t expire_since = NowMs();
      check(host.SendBroadcast(1003, 106), "lan_reach broadcast after expiry");
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      check(finder.DrainDeliveries(host.vip, 1003) == 0, "lan_reach delivers nothing after expiry");
      check(receiver.SendBroadcast(1003, 107), "bcast_reach broadcast after expiry");
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      check(sender.DrainDeliveries(receiver.vip, 1003) == 0,
            "bcast_reach delivers nothing after expiry");
      check(WaitRecompute(expire_rc, expire_since), "reach test recompute runs after expiry");
      const int64_t reach_after = g_test_reach_entries.load();
      check(reach_after == reach_with - 3,
            "reach cleanup erases both expired nested maps and their outer entries");
      Leave(finder);
      Leave(host);
      Leave(sender);
      Leave(receiver);
      check(g_test_index_errors.load() == 0, "reach expiry keeps room and host indices clean");
    }
    g_test_lan_reach_ms.store(30000);

    // M3: a merged room splits in two when the bridge link expires while the
    // two internal links stay alive.
    g_test_link_ttl_ms.store(2000);
    g_test_recompute_ms.store(10);
    g_test_lan_reach_ms.store(300);
    {
      ServicePeer a1, a2, b1, b2;
      check(a1.Register(0x7d00000000000011ull, port, "SplitA1") &&
                a2.Register(0x7d00000000000012ull, port, "SplitA2") &&
                b1.Register(0x7d00000000000013ull, port, "SplitB1") &&
                b2.Register(0x7d00000000000014ull, port, "SplitB2"),
            "split-room peers register");
      for (ServicePeer* p : {&a1, &a2, &b1, &b2}) p->SetNonblocking();
      check(TwoWay(a1, a2, 110) && TwoWay(b1, b2, 120), "two groups form separately");
      check(TwoWay(a2, b1, 130), "bridge merges the groups into one room");
      g_test_now_offset_ms.fetch_add(1200, std::memory_order_relaxed);
      check(TwoWay(a1, a2, 140) && TwoWay(b1, b2, 150), "internal links refresh before bridge expiry");
      g_test_now_offset_ms.fetch_add(900, std::memory_order_relaxed);
      const uint64_t split_rc = g_test_recompute_count.load();
      const int64_t split_since = NowMs();
      check(TwoWay(a1, a2, 155), "internal link refreshes past bridge expiry");
      check(WaitRecompute(split_rc, split_since), "split recompute runs after the bridge expires");
      g_test_bcast_peer_visits.store(0);
      check(a1.SendBroadcast(1003, 160), "split group A broadcasts");
      check(WaitDeliver(a2, a1.vip, 1003, 1) == 1, "split group A member receives");
      std::this_thread::sleep_for(std::chrono::milliseconds(60));
      check(b1.DrainDeliveries(a1.vip, 1003) == 0 && b2.DrainDeliveries(a1.vip, 1003) == 0,
            "split group A broadcast does not cross to group B");
      check(g_test_bcast_peer_visits.load() <= 2, "split room broadcast visits only its group of two");
      g_test_bcast_peer_visits.store(0);
      check(b1.SendBroadcast(1003, 161), "split group B broadcasts");
      check(WaitDeliver(b2, b1.vip, 1003, 1) == 1, "split group B member receives");
      std::this_thread::sleep_for(std::chrono::milliseconds(60));
      check(a1.DrainDeliveries(b1.vip, 1003) == 0 && a2.DrainDeliveries(b1.vip, 1003) == 0,
            "split group B broadcast does not cross to group A");
      check(g_test_index_errors.load() == 0, "split recompute keeps both indices clean");
      Leave(a1);
      Leave(a2);
      Leave(b1);
      Leave(b2);
    }
    g_test_link_ttl_ms.store(20000);
    g_test_lan_reach_ms.store(30000);
    g_test_recompute_ms.store(250);

    // M3: two rooms of several peers stay separate.
    {
      ServicePeer x1, x2, y1, y2;
      check(x1.Register(0x7d00000000000021ull, port, "RoomX1") &&
                x2.Register(0x7d00000000000022ull, port, "RoomX2") &&
                y1.Register(0x7d00000000000023ull, port, "RoomY1") &&
                y2.Register(0x7d00000000000024ull, port, "RoomY2"),
            "two multi-peer rooms register");
      for (ServicePeer* p : {&x1, &x2, &y1, &y2}) p->SetNonblocking();
      check(TwoWay(x1, x2, 170) && TwoWay(y1, y2, 180), "two rooms of two form");
      g_test_bcast_peer_visits.store(0);
      check(x1.SendBroadcast(1003, 190), "room X broadcasts");
      check(WaitDeliver(x2, x1.vip, 1003, 1) == 1, "room X member receives");
      std::this_thread::sleep_for(std::chrono::milliseconds(60));
      check(y1.DrainDeliveries(x1.vip, 1003) == 0 && y2.DrainDeliveries(x1.vip, 1003) == 0,
            "room X broadcast never reaches room Y");
      check(g_test_bcast_peer_visits.load() <= 2, "room X broadcast scans only its two members");
      Leave(x1);
      Leave(x2);
      Leave(y1);
      Leave(y2);
      check(g_test_index_errors.load() == 0, "two multi-peer rooms leave both indices clean");
    }

    // L1: a peer reachable through both reach maps gets a host broadcast once.
    {
      ServicePeer host, finder;
      check(host.Register(0x7d00000000000031ull, port, "OverlapHost") &&
                finder.Register(0x7d00000000000032ull, port, "OverlapFinder"),
            "overlap-reach peers register");
      host.SetNonblocking();
      finder.SetNonblocking();
      check(finder.SendUnicast(host.vip, 1001, 300), "finder gets a host discovery answer");
      check(WaitDeliver(host, finder.vip, 1001, 1) == 1, "discovery answer reaches host");
      check(finder.SendUnicast(host.vip, 1002, 301),
            "finder's first game unicast arrives before any reply");
      check(WaitDeliver(host, finder.vip, 1002, 1) == 1, "first game unicast reaches host");
      g_test_bcast_peer_visits.store(0);
      check(host.SendBroadcast(1003, 302), "host broadcasts through both reach maps");
      check(WaitDeliver(finder, host.vip, 1003, 1) == 1,
            "host broadcast reaches the finder exactly once");
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      check(finder.DrainDeliveries(host.vip, 1003) == 0,
            "overlapping reach maps do not deliver a duplicate broadcast");
      check(g_test_bcast_peer_visits.load() == 2,
            "overlapping reach maps visit the finder once plus the sender");
      Leave(finder);
      Leave(host);
      check(g_test_index_errors.load() == 0, "overlap-reach peers leave clean");
    }

    // H1: shadow routing routes as all and counts searches, hosts, payloads,
    // replies and reply delays; the counters move only in shadow.
    check(SetConfig("shadow"), "shadow search routing setting reloads");
    {
      const char* kCounterNames[] = {
          "port1001_broadcasts",
          "port1001_broadcasts_with_host",
          "port1001_broadcasts_by_hosts",
          "port1001_len_0",
          "port1001_len_1_15",
          "port1001_len_16_63",
          "port1001_len_64_255",
          "port1001_len_256_plus",
          "search_answered_by_host",
          "search_answered_by_non_host",
          "search_replies_from_hosts",
          "search_replies_from_non_hosts",
          "non_host_unicasts_to_searcher",
          "search_reply_delay_lt_500",
          "search_reply_delay_le_2s",
          "search_reply_delay_le_10s",
      };
      auto CounterSnapshot = [&]() {
        std::vector<long long> v;
        for (const char* name : kCounterNames) v.push_back(StatusField(name));
        return v;
      };
      const std::string status0 = HttpBody(GetHttp(http_port, "/status"));
      check(status0.find("\"search_routing\":\"shadow\"") != std::string::npos,
            "/status reports the shadow routing mode");
      check(SearchReplyDelayBucket(0) == 0 && SearchReplyDelayBucket(499) == 0 &&
                SearchReplyDelayBucket(500) == 1 && SearchReplyDelayBucket(2000) == 1 &&
                SearchReplyDelayBucket(2001) == 2 && SearchReplyDelayBucket(10000) == 2 &&
                SearchReplyDelayBucket(10001) == -1,
            "reply delay buckets meet the 2 s window edge exactly, inclusive at 2000 ms");
      const auto base = CounterSnapshot();
      const int kSearch = 0, kWithHost = 1, kHostBcast = 2, kLen0 = 3, kLen1 = 4,
                kLen16 = 5, kLen64 = 6, kLen256 = 7, kAnsHost = 8, kAnsPlain = 9,
                kHostReplies = 10, kPlainReplies = 11, kNonHostUni = 12, kDelay0 = 13,
                kDelay1 = 14, kDelay2 = 15;
      g_test_shadow_log_ms.store(60);
      ServicePeer host, plain, sender;
      check(host.Register(0x7e00000000000001ull, port, "ShadowHost", 2000, true) &&
                plain.Register(0x7e00000000000002ull, port, "ShadowPlain") &&
                sender.Register(0x7e00000000000003ull, port, "ShadowSender"),
            "shadow-test peers register");
      for (ServicePeer* p : {&host, &plain, &sender}) p->SetNonblocking();

      // Plain search with one host registered: denominator and length bucket.
      check(sender.SendBroadcast(1001, 201), "shadow sends a search");
      check(WaitDeliver(host, sender.vip, 1001, 1) == 1 &&
                WaitDeliver(plain, sender.vip, 1001, 1) == 1,
            "shadow routes the search to hosts and plain peers");
      auto now_counters = CounterSnapshot();
      check(now_counters[kSearch] == base[kSearch] + 1 &&
                now_counters[kWithHost] == base[kWithHost] + 1 &&
                now_counters[kHostBcast] == base[kHostBcast] &&
                now_counters[kLen1] == base[kLen1] + 1,
            "shadow counts a plain search with another host and its length bucket");

      // A broadcast from a host is counted separately, and with no other host
      // it does not enter the with_host denominator.
      uint8_t payload[256] = {};
      check(host.SendBroadcastRaw(1001, payload, 16), "host broadcasts on port 1001");
      check(WaitDeliver(sender, host.vip, 1001, 1) == 1 &&
                WaitDeliver(plain, host.vip, 1001, 1) == 1,
            "host port-1001 broadcast routes as all");
      now_counters = CounterSnapshot();
      check(now_counters[kSearch] == base[kSearch] + 2 &&
                now_counters[kHostBcast] == base[kHostBcast] + 1 &&
                now_counters[kLen16] == base[kLen16] + 1 &&
                now_counters[kWithHost] == base[kWithHost] + 1,
            "shadow counts host broadcasts and excludes the sender from the host denominator");

      // Every payload-length bucket moves; 3 and 4 bytes share a bucket.
      for (uint16_t len : {uint16_t{0}, uint16_t{3}, uint16_t{4}, uint16_t{64}, uint16_t{256}}) {
        check(sender.SendBroadcastRaw(1001, payload, len), "shadow sends a length-bucket broadcast");
        check(WaitDeliver(host, sender.vip, 1001, 1) == 1 &&
                  WaitDeliver(plain, sender.vip, 1001, 1) == 1,
              "length-bucket broadcast reaches all peers");
      }
      now_counters = CounterSnapshot();
      check(now_counters[kSearch] == base[kSearch] + 7 &&
                now_counters[kWithHost] == base[kWithHost] + 6 &&
                now_counters[kLen0] == base[kLen0] + 1 &&
                now_counters[kLen1] == base[kLen1] + 3 &&
                now_counters[kLen16] == base[kLen16] + 1 &&
                now_counters[kLen64] == base[kLen64] + 1 &&
                now_counters[kLen256] == base[kLen256] + 1,
            "shadow length histogram covers zero, short, medium and large payloads");

      // Replies, an any-port unicast from a non-host, and delay buckets.
      check(sender.SendBroadcast(1001, 210), "shadow sends a search for replies");
      check(WaitDeliver(host, sender.vip, 1001, 1) == 1 &&
                WaitDeliver(plain, sender.vip, 1001, 1) == 1,
            "reply-test search reaches both peers");
      now_counters = CounterSnapshot();
      check(plain.SendUnicast(sender.vip, 1002, 211), "plain peer unicasts on port 1002");
      check(WaitDeliver(sender, plain.vip, 1002, 1) == 1, "port-1002 unicast reaches searcher");
      check(CounterSnapshot()[kNonHostUni] == now_counters[kNonHostUni] + 1,
            "shadow counts a non-host unicast on another port to a recent searcher");
      check(host.SendUnicast(sender.vip, 1002, 212), "host unicasts on port 1002");
      check(WaitDeliver(sender, host.vip, 1002, 1) == 1, "host port-1002 unicast reaches searcher");
      check(CounterSnapshot()[kNonHostUni] == now_counters[kNonHostUni] + 1,
            "host unicast is not counted in the non-host unicast counter");
      check(host.SendUnicast(sender.vip, 1001, 213), "host answers on port 1001");
      check(WaitDeliver(sender, host.vip, 1001, 1) == 1, "first host answer reaches searcher");
      check(host.SendUnicast(sender.vip, 1001, 214), "host repeats its answer");
      check(WaitDeliver(sender, host.vip, 1001, 1) == 1, "second host answer reaches searcher");
      check(plain.SendUnicast(sender.vip, 1001, 215), "plain peer answers on port 1001");
      check(WaitDeliver(sender, plain.vip, 1001, 1) == 1, "plain answer reaches searcher");
      now_counters = CounterSnapshot();
      check(now_counters[kHostReplies] == base[kHostReplies] + 2 &&
                now_counters[kPlainReplies] == base[kPlainReplies] + 1 &&
                now_counters[kAnsHost] == base[kAnsHost] + 1 &&
                now_counters[kAnsPlain] == base[kAnsPlain] + 1 &&
                now_counters[kDelay0] == base[kDelay0] + 3 &&
                now_counters[kNonHostUni] == base[kNonHostUni] + 2,
            "shadow counts host and non-host replies, answered searches once, and sub-500ms delays");

      // 1.5 s reply is inside the 2 s window; 2.5 s is outside it but still in
      // the <=10 s delay bucket (virtual clock, 500 ms clear of the edge).
      check(sender.SendBroadcast(1001, 216), "search for the inside-window boundary");
      check(WaitDeliver(host, sender.vip, 1001, 1) == 1 &&
                WaitDeliver(plain, sender.vip, 1001, 1) == 1,
            "inside-window boundary search delivered");
      const auto before_inside = CounterSnapshot();
      g_test_now_offset_ms.fetch_add(1500, std::memory_order_relaxed);
      check(host.SendUnicast(sender.vip, 1001, 217), "host replies at 1.5 s");
      check(WaitDeliver(sender, host.vip, 1001, 1) == 1, "1.5 s reply reaches searcher");
      now_counters = CounterSnapshot();
      check(now_counters[kHostReplies] == before_inside[kHostReplies] + 1 &&
                now_counters[kAnsHost] == before_inside[kAnsHost] + 1 &&
                now_counters[kDelay1] == before_inside[kDelay1] + 1,
            "a 1.5 s reply counts inside the window and in the under-2s delay bucket");
      check(sender.SendBroadcast(1001, 218), "search for the outside-window boundary");
      check(WaitDeliver(host, sender.vip, 1001, 1) == 1 &&
                WaitDeliver(plain, sender.vip, 1001, 1) == 1,
            "outside-window boundary search delivered");
      const auto before_outside = CounterSnapshot();
      g_test_now_offset_ms.fetch_add(2500, std::memory_order_relaxed);
      check(plain.SendUnicast(sender.vip, 1001, 219), "plain peer replies at 2.5 s");
      check(WaitDeliver(sender, plain.vip, 1001, 1) == 1, "2.5 s reply reaches searcher");
      now_counters = CounterSnapshot();
      check(now_counters[kPlainReplies] == before_outside[kPlainReplies] + 1 &&
                now_counters[kAnsPlain] == before_outside[kAnsPlain] + 1 &&
                now_counters[kDelay2] == before_outside[kDelay2] + 1 &&
                now_counters[kNonHostUni] == before_outside[kNonHostUni],
            "a 2.5 s non-host reply moves the non-host role and the over-2s delay bucket");
      check(sender.SendBroadcast(1001, 224), "search for a slow host reply");
      check(WaitDeliver(host, sender.vip, 1001, 1) == 1 &&
                WaitDeliver(plain, sender.vip, 1001, 1) == 1,
            "slow host search delivered");
      const auto before_slow_host = CounterSnapshot();
      g_test_now_offset_ms.fetch_add(2500, std::memory_order_relaxed);
      check(host.SendUnicast(sender.vip, 1001, 225), "host replies at 2.5 s");
      check(WaitDeliver(sender, host.vip, 1001, 1) == 1, "2.5 s host reply reaches searcher");
      now_counters = CounterSnapshot();
      check(now_counters[kHostReplies] == before_slow_host[kHostReplies] + 1 &&
                now_counters[kAnsHost] == before_slow_host[kAnsHost] + 1 &&
                now_counters[kDelay2] == before_slow_host[kDelay2] + 1,
            "a 2.5 s host reply moves the host role and the over-2s delay bucket");

      // Grace host counts as host for reply classification; after the grace
      // expires the rebuilt host index classifies it as a non-host.
      g_test_host_grace_ms.store(200);
      check(host.SetHost(false), "host sends one stray is_host=0 heartbeat");
      check(sender.SendBroadcast(1001, 220), "search while the host is in grace");
      check(WaitDeliver(host, sender.vip, 1001, 1) == 1 &&
                WaitDeliver(plain, sender.vip, 1001, 1) == 1,
            "search during grace delivered");
      const auto before_grace_reply = CounterSnapshot();
      check(host.SendUnicast(sender.vip, 1001, 221), "grace host replies on port 1001");
      check(WaitDeliver(sender, host.vip, 1001, 1) == 1, "grace host reply reaches searcher");
      now_counters = CounterSnapshot();
      check(now_counters[kHostReplies] == before_grace_reply[kHostReplies] + 1 &&
                now_counters[kAnsHost] == before_grace_reply[kAnsHost] + 1,
            "a peer inside its grace counts as a host for reply classification");
      g_test_now_offset_ms.fetch_add(250, std::memory_order_relaxed);
      const uint64_t grace_rc = g_test_recompute_count.load();
      const int64_t grace_since = NowMs();
      check(sender.SendBroadcast(1001, 222), "search after grace expiry");
      check(WaitDeliver(host, sender.vip, 1001, 1) == 1 &&
                WaitDeliver(plain, sender.vip, 1001, 1) == 1,
            "post-grace search delivered");
      check(WaitRecompute(grace_rc, grace_since),
            "recompute rebuilds host_peers after grace expiry");
      const auto before_expired_reply = CounterSnapshot();
      check(host.SendUnicast(sender.vip, 1001, 223), "expired-grace host replies on port 1001");
      check(WaitDeliver(sender, host.vip, 1001, 1) == 1, "expired-grace reply reaches searcher");
      now_counters = CounterSnapshot();
      check(now_counters[kHostReplies] == before_expired_reply[kHostReplies] &&
                now_counters[kPlainReplies] == before_expired_reply[kPlainReplies] + 1 &&
                now_counters[kAnsPlain] == before_expired_reply[kAnsPlain] + 1,
            "after the grace the rebuilt host index classifies the reply as non-host");
      g_test_host_grace_ms.store(15000);

      // M1: a room-mate's game traffic to a searcher does not count; a
      // stranger's first unicast to the searcher does.
      check(TwoWay(sender, plain, 250), "searcher and plain peer share a room");
      check(sender.SendBroadcast(1001, 251), "search with a room-mate online");
      check(WaitDeliver(host, sender.vip, 1001, 1) == 1 &&
                WaitDeliver(plain, sender.vip, 1001, 1) == 1,
            "room-mate search delivered");
      const auto before_roommate = CounterSnapshot();
      check(plain.SendUnicast(sender.vip, 1002, 252), "room-mate sends game traffic to searcher");
      check(WaitDeliver(sender, plain.vip, 1002, 1) == 1, "room-mate game traffic reaches searcher");
      check(CounterSnapshot()[kNonHostUni] == before_roommate[kNonHostUni],
            "room-mate game traffic to a searcher does not count as a non-host search answer");
      ServicePeer stranger;
      check(stranger.Register(0x7e00000000000004ull, port, "ShadowStranger"),
            "stranger peer registers");
      stranger.SetNonblocking();
      check(sender.SendBroadcast(1001, 253), "search with a stranger online");
      check(WaitDeliver(host, sender.vip, 1001, 1) == 1 &&
                WaitDeliver(plain, sender.vip, 1001, 1) == 1 &&
                WaitDeliver(stranger, sender.vip, 1001, 1) == 1,
            "stranger search delivered");
      check(stranger.SendUnicast(sender.vip, 1002, 254), "stranger sends first unicast to searcher");
      check(WaitDeliver(sender, stranger.vip, 1002, 1) == 1, "stranger unicast reaches searcher");
      check(CounterSnapshot()[kNonHostUni] == before_roommate[kNonHostUni] + 1,
            "a stranger's first unicast to a recent searcher counts once");
      Leave(stranger);

      Leave(sender);
      Leave(plain);
      Leave(host);
      const auto shadow_counts = CounterSnapshot();

      // Counters stay still while routing is all or hosts, and survive reload.
      check(SetConfig("hosts"), "hosts routing for the shadow-still test");
      {
        ServicePeer h, p, s;
        check(h.Register(0x7e00000000000011ull, port, "StillHost", 2000, true) &&
                  p.Register(0x7e00000000000012ull, port, "StillPlain") &&
                  s.Register(0x7e00000000000013ull, port, "StillSender"),
              "hosts routing peers register");
        for (ServicePeer* x : {&h, &p, &s}) x->SetNonblocking();
        check(s.SendBroadcast(1001, 230), "hosts routing search");
        check(WaitDeliver(h, s.vip, 1001, 1) == 1, "hosts search reaches host");
        check(h.SendUnicast(s.vip, 1001, 231), "hosts host replies");
        check(WaitDeliver(s, h.vip, 1001, 1) == 1, "hosts reply reaches sender");
        check(p.SendUnicast(s.vip, 1002, 232), "hosts plain unicast");
        check(WaitDeliver(s, p.vip, 1002, 1) == 1, "hosts plain unicast reaches sender");
        Leave(s);
        Leave(p);
        Leave(h);
      }
      check(CounterSnapshot() == shadow_counts, "shadow counters stay still in hosts routing");
      check(SetConfig("all"), "all routing for the shadow-still test");
      {
        ServicePeer h, p, s;
        check(h.Register(0x7e00000000000021ull, port, "AllHost2", 2000, true) &&
                  p.Register(0x7e00000000000022ull, port, "AllPlain2") &&
                  s.Register(0x7e00000000000023ull, port, "AllSender2"),
              "all routing peers register");
        for (ServicePeer* x : {&h, &p, &s}) x->SetNonblocking();
        check(s.SendBroadcast(1001, 233), "all routing search");
        check(WaitDeliver(h, s.vip, 1001, 1) == 1 &&
                  WaitDeliver(p, s.vip, 1001, 1) == 1,
              "all routing search reaches host and plain");
        check(h.SendUnicast(s.vip, 1001, 234), "all routing host replies");
        check(WaitDeliver(s, h.vip, 1001, 1) == 1, "all routing reply reaches sender");
        Leave(s);
        Leave(p);
        Leave(h);
      }
      check(CounterSnapshot() == shadow_counts, "shadow counters stay still in all routing");
      check(SetConfig("shadow"), "shadow routing returns after the all/hosts checks");
      check(CounterSnapshot() == shadow_counts, "shadow counters survive a mode reload");
      {
        ServicePeer h, p, s;
        check(h.Register(0x7e00000000000031ull, port, "PersistHost", 2000, true) &&
                  p.Register(0x7e00000000000032ull, port, "PersistPlain") &&
                  s.Register(0x7e00000000000033ull, port, "PersistSender"),
              "persistence peers register");
        for (ServicePeer* x : {&h, &p, &s}) x->SetNonblocking();
        check(s.SendBroadcast(1001, 240), "shadow search before reload");
        check(WaitDeliver(h, s.vip, 1001, 1) == 1 &&
                  WaitDeliver(p, s.vip, 1001, 1) == 1,
              "pre-reload shadow search delivered");
        const auto persisted = CounterSnapshot();
        check(persisted[kSearch] == shadow_counts[kSearch] + 1 &&
                  persisted[kWithHost] == shadow_counts[kWithHost] + 1,
              "shadow counter increased before the persistence reload");
        check(SetConfig("all") && SetConfig("shadow"), "shadow mode cycles through all");
        check(CounterSnapshot() == persisted, "shadow counters persist across reloads");
        Leave(s);
        Leave(p);
        Leave(h);
      }
      g_test_shadow_log_ms.store(kShadowLogMs);
    }
    check(SetConfig("hosts"), "hosts search routing setting reloads after shadow");
    {
      ServicePeer host, plain, sender;
      check(host.Register(0x7e00000000000041ull, port, "HostOnly", 2000, true) &&
                plain.Register(0x7e00000000000042ull, port, "PlainOnly") &&
                sender.Register(0x7e00000000000043ull, port, "HostSender"),
            "hosts-routing peers register");
      for (ServicePeer* p : {&host, &plain, &sender}) p->SetNonblocking();
      check(sender.SendBroadcast(1001, 250), "hosts routing ignores plain peers");
      check(WaitDeliver(host, sender.vip, 1001, 1) == 1, "hosts routing reaches the host");
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
      check(plain.DrainDeliveries(sender.vip, 1001) == 0,
            "hosts routing does not reach a plain peer");
      Leave(sender);
      Leave(plain);
      Leave(host);
    }
    check(SetConfig("all"), "all search routing restores after hosts");
    // A line from the server's admins (/api/say).
    {
      const std::string say = "/api/say?key=" + admin_key;
      auto Say = [&](const std::string& text, const std::string& room = "") {
        return Panel(http_port, "POST", say + "&text=" + PercentAll(text) + (room.empty() ? "" : "&room=" + room), "");
      };
      auto Answered = [](const std::string& reply, int players, int in_sessions) {
        return reply.find(" 200 ") != std::string::npos &&
               HttpBody(reply) == "{\"ok\":true,\"players\":" + std::to_string(players) +
                                      ",\"in_sessions\":" + std::to_string(in_sessions) + "}";
      };
      auto Refused = [&](const std::string& reply, const char* status) {
        return reply.find(std::string(" ") + status + " ") != std::string::npos;
      };
      ServicePeer a, b, c, d, lone;
      check(a.Register(0x7f00000000000001ull, port, "SayA") && b.Register(0x7f00000000000002ull, port, "SayB") &&
                c.Register(0x7f00000000000003ull, port, "SayC") && d.Register(0x7f00000000000004ull, port, "SayD") &&
                lone.Register(0x7f00000000000005ull, port, " s.Er V.e r. "),
            "say peers register");
      for (ServicePeer* p : {&a, &b, &c, &d, &lone}) p->SetNonblocking();
      check(TwoWay(a, b, 300) && TwoWay(c, d, 310), "say peers form two rooms");
      ChatGot got;

      // 240 bytes of UTF-8, the most a line may hold.
      std::string longest;
      for (int i = 0; i < 80; ++i) longest += "\xE2\x82\xAC";
      check(Answered(Say(longest), 5, 4), "a line to everyone is queued for every player");
      for (ServicePeer* p : {&a, &b, &c, &d, &lone})
        check(RecvChat(*p, &got, 2000) && got.name == "SERVER" && got.text == longest,
              "a player of either room gets the line as SERVER");

      const std::string room = VipStr((std::min)(c.vip, d.vip));
      check(Answered(Say("room two & + = %", room), 2, 2), "a line to one room is queued for that room");
      check(RecvChat(c, &got, 2000) && got.text == "room two & + = %" && RecvChat(d, &got, 2000),
            "the chosen room gets the line unchanged");
      check(!RecvChat(a, &got, 200) && !RecvChat(b, &got, 50), "the other room gets nothing");
      check(Answered(Say("nobody", "10.255.255.254"), 0, 0), "a room that is gone reaches nobody");

      const std::string text = "&text=refused";
      check(Refused(Panel(http_port, "POST", "/api/say?key=wrong" + text, ""), "403"), "say refuses a wrong key");
      check(Refused(Panel(http_port, "POST", "/api/say?text=refused", ""), "403"), "say refuses a missing key");
      check(Refused(Panel(http_port, "POST", say + text, "http://evil.example"), "403"), "say refuses a wrong origin");
      check(Refused(Panel(http_port, "POST", say + text, nullptr), "403"), "say refuses a missing origin");
      check(Refused(Panel(http_port, "GET", say + text, ""), "405"), "say refuses GET");
      check(Refused(Say(""), "400"), "say refuses empty text");
      check(Refused(Say("   "), "400"), "say refuses blank text");
      check(Refused(Say(std::string(larecomp::chat::kTextMax + 1, 'x')), "400"), "say refuses too long text");
      check(Refused(Say("broken \xC3"), "400"), "say refuses broken UTF-8");
      check(Refused(Say("two\nlines"), "400"), "say refuses a control character");
      check(Refused(Say(std::string("cut\0off", 7)), "400"), "say refuses a NUL");
      check(Refused(Say("x", "not-a-room"), "400"), "say refuses a bad room");
      check(!RecvChat(a, &got, 200) && !RecvChat(c, &got, 50), "a refused line reaches nobody");

      // The same line to the same place again at once is refused; elsewhere, or later, it is not.
      check(Answered(Say("once", room), 2, 2) && RecvChat(c, &got, 2000) && RecvChat(d, &got, 2000),
            "a line is sent once");
      check(Refused(Say("once", room), "409"), "the same line to the same room again is refused");
      check(!RecvChat(c, &got, 200), "the refused repeat reaches nobody");
      check(Answered(Say("once"), 5, 4), "the same line to everyone is another message");
      for (ServicePeer* p : {&a, &b, &c, &d, &lone}) check(RecvChat(*p, &got, 2000), "it arrives");
      g_test_now_offset_ms.fetch_add(kSayRepeatMs + 100, std::memory_order_relaxed);
      check(Answered(Say("once", room), 2, 2) && RecvChat(c, &got, 2000) && RecvChat(d, &got, 2000),
            "the same line is accepted again a few seconds later");

      // The relay's loop is held up: no answer in time, and the line goes out all the same.
      {
        g_test_packet_hook = [](uint8_t) {
          g_test_packet_hook = nullptr;
          std::this_thread::sleep_for(std::chrono::milliseconds(3000));
        };
        larecomp::browser::DetailsMsg details{};
        ServiceDetails(port, 41, &details);
        const std::string late = Say("late", room);
        check(Refused(late, "503") && HttpBody(late) == "No answer yet. The message may still go out.",
              "a late answer does not claim the line was not sent");
        check(RecvChat(c, &got, 3000) && got.text == "late" && RecvChat(d, &got, 2000), "the late line arrives");
        check(Refused(Say("late", room), "409"), "pressing again after no answer does not send it twice");
      }

      SendChat(lone, 1, "it is me, the server");
      check(RecvChat(lone, &got, 2000) && got.name == "Player" && got.text == "it is me, the server",
            "a player named like the server appears as Player");

      // a never acknowledges: the others get the next line without waiting for it.
      check(Answered(Say("first"), 5, 4) && Answered(Say("second"), 5, 4), "two lines in a row are queued");
      check(RecvChat(a, &got, 2000, false) && got.text == "first", "the silent player is sent the first line");
      for (ServicePeer* p : {&b, &c, &d, &lone})
        check(RecvChat(*p, &got, 2000) && got.text == "first" && RecvChat(*p, &got, 300) && got.text == "second",
              "a silent player holds up no other");
      check(RecvChat(a, &got, 1000, false) && got.text == "first", "the silent player is sent the line again");
      for (ServicePeer* p : {&a, &b, &c, &d, &lone}) Leave(*p);

      // A full server: sent in batches, and everybody gets it.
      {
        constexpr int kMany = 300;
        std::vector<std::unique_ptr<ServicePeer>> many;
        bool registered = true;
        for (int i = 0; i < kMany && registered; ++i) {
          many.push_back(std::make_unique<ServicePeer>());
          registered = many.back()->Register(0x7f10000000000000ull + i, port, ("Many" + std::to_string(i)).c_str());
          many.back()->SetNonblocking();
        }
        check(registered, "300 players register");
        // Batches far apart, so that "not all at once" can be seen.
        g_test_say_every_ms.store(200);
        check(Answered(Say("slow batches"), kMany, 0), "a line is queued for 300 players");
        std::vector<bool> have(kMany);
        int count = 0;
        auto Collect = [&](const char* want, bool ack) {
          for (int i = 0; i < kMany; ++i) {
            ChatGot line;
            if (have[i] || !RecvChat(*many[i], &line, 0, ack) || line.text != want) continue;
            have[i] = true;
            ++count;
          }
          return count;
        };
        const int early = Collect("slow batches", true);
        check(early >= 1 && early < 200, "300 players are not sent to in one burst");
        const auto slow_end = http::Clock::now() + std::chrono::seconds(8);
        while (Collect("slow batches", true) < kMany && http::Clock::now() < slow_end)
          std::this_thread::sleep_for(std::chrono::milliseconds(5));
        check(count == kMany, "every one of the 300 players gets the line");

        g_test_say_every_ms.store(kSayEveryMs);
        std::this_thread::sleep_for(std::chrono::milliseconds(2100));  // the slow hold times have passed
        have.assign(kMany, false);
        count = 0;
        const auto asked = http::Clock::now();
        check(Answered(Say("at full speed"), kMany, 0), "a second line is queued for 300 players");
        const auto answered = http::Clock::now();
        while (Collect("at full speed", true) < kMany && http::Clock::now() < asked + std::chrono::seconds(8))
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const auto done = http::Clock::now();
        auto Ms = [&](http::Clock::time_point t) {
          return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(t - asked).count());
        };
        std::fprintf(stderr, "say to %d players: answered after %lld ms, all received after %lld ms\n", kMany,
                     Ms(answered), Ms(done));
        check(count == kMany && done - asked < std::chrono::seconds(2), "300 players get a line within 2 s");
        for (auto& p : many) Leave(*p);
      }
    }

    check(g_test_index_errors.load() == 0, "routing indices stay consistent through all new tests");
  }
#endif

  // SaveName waits for a changed server.toml to settle before writing.
  g_identity_reload_ms.store(100000000);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  {
    std::error_code ec;
    fs::remove(data_dir / "relay_name.txt", ec);
  }
  WriteFile(data_dir / "server.toml", "identity_master_key = \"\"\ndescription = \"After name\"\n");
  check(!SaveName("Renamed"), "SaveName refuses a changed config before it settles");
  check(!fs::exists(data_dir / "relay_name.txt"),
        "refused SaveName leaves relay_name.txt unwritten");
  check(LoadIdentity(false), "changed config settles on the second poll");
  check(SaveName("Renamed"), "SaveName accepts after the changed config settles");
  {
    std::ifstream in(data_dir / "relay_name.txt");
    std::string line;
    std::getline(in, line);
    check(line == "Renamed" && g_server_name == "Renamed" && g_ident.description == "After name",
          "SaveName writes the name after the config settles");
  }

  check(std::system(("\"" + std::string(argv[0]) + "\" --ordinary-stop").c_str()) == 0,
        "an ordinary stop sends the players no line");

#ifdef LARECOMP_RELAY_TESTING
  check(std::system(("\"" + std::string(argv[0]) + "\" --drain-admission").c_str()) == 0,
        "a draining relay keeps the players whose proofs it can no longer renew");
#endif

  // A drain tells the players, once.
  {
    ServicePeer p;
    check(p.Register(0x7f20000000000001ull, port, "Drained"), "a player registers before the drain");
    p.SetNonblocking();
    const std::string drain = "/drain?key=" + admin_key;
    check(Panel(http_port, "POST", drain, nullptr).find(" 200 ") != std::string::npos, "drain is accepted");
    ChatGot got;
    check(RecvChat(p, &got, 2000) && got.name == "SERVER" && got.text == kRestartLine,
          "a drain sends the restart line");
    check(Panel(http_port, "POST", drain, nullptr).find(" 200 ") != std::string::npos, "a second drain is accepted");
    check(!RecvChat(p, &got, 600), "the restart line is sent only once");
    // It stays: a draining relay with no players stops by itself, and the stop below is checked with SIGTERM.
  }

  // SIGTERM with a slow HTTP client (connected, sends nothing) and a client
  // that stops reading a mod download: state is saved first and stop is bounded.
  socket_t idle_client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(0x7f000001);
    a.sin_port = htons(http_port);
    if (idle_client == INVALID_SOCKET || connect(idle_client, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0)
      check(false, "idle HTTP client connects");
  }
  socket_t slow_client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(0x7f000001);
    a.sin_port = htons(http_port);
    int rcvbuf_size = 4096;
    if (slow_client != INVALID_SOCKET) {
      setsockopt(slow_client, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcvbuf_size),
                 sizeof(rcvbuf_size));
      if (connect(slow_client, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0) {
        const std::string req =
            "GET /mods/file/bigmod/big.bin HTTP/1.1\r\nHost: localhost\r\n\r\n";
        send(slow_client, req.data(), static_cast<int>(req.size()), 0);
      } else {
        LARECOMP_CLOSESOCK(slow_client);
        slow_client = INVALID_SOCKET;
      }
    }
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  check(slow_client != INVALID_SOCKET && g_downloads.load() >= 1,
        "slow mod download is in progress before stop");

#ifdef LARECOMP_RELAY_TESTING
  g_test_slow_mods_entered.store(false);
  g_test_slow_mods_release.store(false);
  g_test_mods_hook = [] {
    g_test_slow_mods_entered.store(true);
    while (!g_test_slow_mods_release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  };
  {
    std::lock_guard<std::mutex> lk(g_mods_wake_mtx);
    g_mods_dirty = true;
  }
  g_mods_wake.notify_one();
  for (int i = 0; i < 100 && !g_test_slow_mods_entered.load(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  check(g_test_slow_mods_entered.load(), "mods helper blocks before stop");
#endif

  // Remove the state file first so the check sees the save made while stopping.
  {
    std::error_code ec;
    fs::remove(data_dir / "relay_state.txt", ec);
    fs::remove(data_dir / "relay_state.txt.bak", ec);
  }
  const auto stop_start = std::chrono::steady_clock::now();
  std::raise(SIGTERM);
  const auto join_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (relay_rc.load() == -1 && std::chrono::steady_clock::now() < join_deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  if (relay_rc.load() == -1) {
    g_test_slow_mods_release.store(true);
    std::fprintf(stderr, "FAIL: relay did not stop within 10 s after SIGTERM\n");
    std::_Exit(1);
  }
  relay.join();
#ifdef LARECOMP_RELAY_TESTING
  g_test_slow_mods_release.store(true);
#endif
  const auto stop_elapsed = std::chrono::steady_clock::now() - stop_start;
#ifdef LARECOMP_RELAY_TESTING
  check(relay_rc.load() == 3, "stuck helper reports a distinct failure code");
#else
  check(relay_rc.load() == 0, "SIGTERM exits 0");
#endif
  check(stop_elapsed < std::chrono::seconds(5), "stop with slow HTTP clients is bounded");
  check(g_downloads.load() == 0, "stuck mod download ends on stop");
  check(g_http_stopped.load() && g_announce_stopped.load(),
        "HTTP and announce helpers stop despite the slow clients");
  if (idle_client != INVALID_SOCKET) LARECOMP_CLOSESOCK(idle_client);
  if (slow_client != INVALID_SOCKET) LARECOMP_CLOSESOCK(slow_client);
  bool state_saved = false;
  {
    std::ifstream in(data_dir / "relay_state.txt");
    std::string line;
    state_saved = static_cast<bool>(std::getline(in, line)) && line.rfind("next_vip ", 0) == 0;
  }
  check(state_saved, "SIGTERM saves relay_state.txt in the data directory");
  std::this_thread::sleep_for(std::chrono::milliseconds(50));

  const std::string log = capture.Finish();
  check(log.find("version " + std::string(kServerVersion)) != std::string::npos,
        "startup log prints the version");
  check(log.find("relay stopping (saving state)") != std::string::npos, "stop is logged");
  check(log.find("ERROR server.toml: line 1: unterminated string") != std::string::npos,
        "malformed server.toml reload is logged");
  check(log.find("ERROR server.toml: identity_master_key must be 64 hex digits") != std::string::npos,
        "invalid identity_master_key reload is logged");
  check(log.find("WARNING nick check: OFF") != std::string::npos,
        "switching the nick check off is logged as a warning");
  check(log.find("relay bans file") != std::string::npos, "malformed ban lines are warned about");
  {
    const size_t at = log.find("search routing shadow: ");
    check(at != std::string::npos, "shadow routing logs aggregate counters");
    if (at != std::string::npos) {
      const size_t end = log.find('\n', at);
      const std::string line = log.substr(at, end == std::string::npos ? std::string::npos : end - at);
      check(line.find("hosts=") != std::string::npos &&
                line.find("uptime_s=") != std::string::npos &&
                line.find("port1001_broadcasts=") != std::string::npos &&
                line.find("with_host=") != std::string::npos &&
                line.find("host_bcasts=") != std::string::npos &&
                line.find("len0=") != std::string::npos &&
                line.find("len1_15=") != std::string::npos &&
                line.find("len16_63=") != std::string::npos &&
                line.find("len64_255=") != std::string::npos &&
                line.find("len256_plus=") != std::string::npos &&
                line.find("answered_host=") != std::string::npos &&
                line.find("answered_non_host=") != std::string::npos &&
                line.find("host_replies=") != std::string::npos &&
                line.find("non_host_replies=") != std::string::npos &&
                line.find("non_host_unicasts=") != std::string::npos &&
                line.find("delay_lt500=") != std::string::npos &&
                line.find("delay_le2s=") != std::string::npos &&
                line.find("delay_le10s=") != std::string::npos,
            "shadow log carries all counters and the hosts count");
      check(line.find("10.0.") == std::string::npos && line.find("gt=") == std::string::npos &&
                line.find("ShadowHost") == std::string::npos &&
                line.find("ShadowPlain") == std::string::npos,
            "shadow log has no addresses or gamertags");
    }
  }
#ifdef LARECOMP_RELAY_TESTING
  check(log.find("ERROR packet handling failed: packet boom") != std::string::npos,
        "packet exception is logged");
  check(log.find("ERROR mods thread: mods boom") != std::string::npos,
        "helper thread exception is logged");
  check(log.find("ERROR http loop: http boom") != std::string::npos,
        "HTTP loop exception is logged");
  check(log.find("ERROR packet handling failed: peer boom") != std::string::npos,
        "peer creation exception is logged");
  check(log.find("ERROR helpers did not stop within the shutdown deadline") != std::string::npos,
        "stuck helper shutdown timeout is logged");
#endif
  check(!admin_key.empty() && log.find(admin_key) == std::string::npos, "admin key never appears in the log");
  if (failures) std::fprintf(stderr, "relay log:\n%s\n", log.c_str());

  std::error_code ec;
  fs::remove_all(root, ec);
  std::printf("relay service: %d failure(s)\n", failures);
  std::_Exit(failures ? 1 : 0);
}

// Host test of the master admin panel: off by default, loopback only, its own key,
// Host and Origin checks, hiding a relay and showing it again across a restart, hostile
// names as plain text and a read-only nick lookup. Every socket is on loopback.
//
//   cmake --build <build dir> --target larecomp_master_admin_test
//   <build dir>/larecomp_master_admin_test
//

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#define main larecomp_master_program_main
#include "master_server_main.cpp"
#undef main

#include "identity_registry.h"

namespace fs = std::filesystem;
namespace id = larecomp::identity;

namespace {

int g_checks = 0;
int g_failures = 0;
void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}
bool Has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

constexpr socket_t kBad = static_cast<socket_t>(INVALID_SOCKET);
void CloseSock(socket_t s) {
  if (s == kBad) return;
#if defined(_WIN32)
  closesocket(s);
#else
  close(s);
#endif
}

struct Reply {
  bool ok = false;
  int status = 0;
  std::string head, body;
};

// One request with exactly the headers given (no Host unless listed).
Reply Raw(uint16_t port, const std::string& method, const std::string& path,
          const std::vector<std::string>& headers, const std::string& body = {},
          uint32_t to_address = 0x7f000001) {
  Reply reply;
  socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == kBad) return reply;
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = htonl(to_address);
  if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
    CloseSock(s);
    return reply;
  }
  std::string request = method + " " + path + " HTTP/1.1\r\n";
  for (const auto& h : headers) request += h + "\r\n";
  if (method == "POST") request += "Content-Length: " + std::to_string(body.size()) + "\r\n";
  request += "Connection: close\r\n\r\n" + body;
  size_t sent = 0;
  while (sent < request.size()) {
    const int n = send(s, request.data() + sent, static_cast<int>(request.size() - sent), 0);
    if (n <= 0) break;
    sent += static_cast<size_t>(n);
  }
  std::string raw;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline) {
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(s, &rd);
    timeval tv{0, 200000};
    if (select(static_cast<int>(s) + 1, &rd, nullptr, nullptr, &tv) <= 0) continue;
    char buf[4096];
    const int n = recv(s, buf, sizeof(buf), 0);
    if (n <= 0) break;
    raw.append(buf, static_cast<size_t>(n));
  }
  CloseSock(s);
  const size_t head_end = raw.find("\r\n\r\n");
  if (head_end == std::string::npos) return reply;
  reply.head = raw.substr(0, head_end);
  reply.body = raw.substr(head_end + 4);
  const size_t sp = reply.head.find(' ');
  if (sp != std::string::npos) reply.status = std::atoi(reply.head.c_str() + sp + 1);
  reply.ok = reply.status > 0;
  return reply;
}

std::string AdminHost(uint16_t admin) { return "Host: 127.0.0.1:" + std::to_string(admin); }
std::string AdminOrigin(uint16_t admin) { return "Origin: http://127.0.0.1:" + std::to_string(admin); }

uint16_t FreePortForBoth() {
  std::mt19937 rng(static_cast<uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::uniform_int_distribution<int> pick(31600, 31699);
  for (int attempt = 0; attempt < 100; ++attempt) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7f000001);
    addr.sin_port = htons(static_cast<uint16_t>(pick(rng)));
    socket_t udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (udp == kBad) continue;
    if (bind(udp, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
      CloseSock(udp);
      continue;
    }
    socket_t tcp = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    const bool ok = tcp != kBad && bind(tcp, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
    CloseSock(tcp);
    CloseSock(udp);
    if (ok) return ntohs(addr.sin_port);
  }
  return 0;
}

void ResetMaster() {
  g_stop = false;
  g_accept_announce_from = 0;
  std::lock_guard<std::mutex> lk(g_mtx);
  g_listed.clear();
  g_pending.clear();
  g_to_resolve.clear();
}

// A relay that announces and answers the master's probe.
struct FakeRelay {
  socket_t sock = kBad;
  uint16_t port = 0;
  uint8_t secret[16];
  std::string name;
  std::atomic<bool> stop{false};
  std::thread thread;

  bool Open(const std::string& relay_name) {
    name = relay_name;
    for (int i = 0; i < 16; ++i) secret[i] = static_cast<uint8_t>(i * 17 + 3);
    sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(0x7f000001);
    if (sock == kBad || bind(sock, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) return false;
    socklen_t len = sizeof(a);
    getsockname(sock, reinterpret_cast<sockaddr*>(&a), &len);
    port = ntohs(a.sin_port);
    thread = std::thread([this] {
      while (!stop.load()) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(sock, &rd);
        timeval tv{0, 100000};
        if (select(static_cast<int>(sock) + 1, &rd, nullptr, nullptr, &tv) <= 0) continue;
        char buf[2048];
        sockaddr_in from{};
        socklen_t fl = sizeof(from);
        const int n = recvfrom(sock, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &fl);
        if (n < static_cast<int>(sizeof(br::Header))) continue;
        const auto* h = reinterpret_cast<const br::Header*>(buf);
        if (h->magic != br::kMagic || h->type != br::kDetailsQuery) continue;
        const auto* q = reinterpret_cast<const br::DetailsMsg*>(buf);
        br::DetailsMsg a2{};
        a2.hdr = *h;
        a2.hdr.type = br::kDetails;
        a2.token = q->token;
        a2.proof = br::ListingProof(secret, q->token);
        a2.players = 7;
        a2.rooms = 2;
        a2.relay_port = port;
        std::strncpy(a2.name, name.c_str(), sizeof(a2.name) - 1);
        sendto(sock, reinterpret_cast<const char*>(&a2), static_cast<int>(sizeof(a2)), 0,
               reinterpret_cast<sockaddr*>(&from), fl);
      }
    });
    return true;
  }
  void Announce(uint16_t master_port) {
    br::AnnounceMsg msg{};
    msg.hdr.magic = br::kMagic;
    msg.hdr.version = br::kVersion;
    msg.hdr.type = br::kAnnounce;
    std::memcpy(msg.secret, secret, 16);
    msg.public_port = port;
    std::strncpy(msg.public_host, "127.0.0.1", sizeof(msg.public_host) - 1);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(master_port);
    a.sin_addr.s_addr = htonl(0x7f000001);
    sendto(sock, reinterpret_cast<const char*>(&msg), static_cast<int>(sizeof(msg)), 0,
           reinterpret_cast<sockaddr*>(&a), sizeof(a));
  }
  ~FakeRelay() {
    stop = true;
    if (thread.joinable()) thread.join();
    CloseSock(sock);
  }
};

struct Run {
  std::atomic<int> result{-1};
  std::thread thread;
  std::vector<std::string> storage;
  std::vector<char*> argv;
  void Start(const std::vector<std::string>& args) {
    storage = args;
    for (auto& s : storage) argv.push_back(s.data());
    ResetMaster();
    thread = std::thread([this] { result = larecomp_master_program_main(static_cast<int>(argv.size()), argv.data()); });
  }
  void Stop() {
    g_stop = true;
    if (thread.joinable()) thread.join();
  }
};

bool WaitStatus(uint16_t port) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(8);
  while (std::chrono::steady_clock::now() < end) {
    const Reply r = Raw(port, "GET", "/status", {"Host: 127.0.0.1"});
    if (r.ok && r.status == 200) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
  }
  return false;
}
bool WaitServers(uint16_t port, const std::string& key, bool present) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(8);
  while (std::chrono::steady_clock::now() < end) {
    const Reply r = Raw(port, "GET", "/servers", {"Host: 127.0.0.1"});
    if (r.ok && Has(r.body, key) == present) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return false;
}
std::string ReadAll(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
std::string ClaimRequest(const id::KeyPair& key, const std::string& nick) {
  const int64_t now = id::NowUnix();
  const std::string pub = id::ToHex(key.pub, 32);
  const std::string salt = "0123456789ABCDEF";
  uint8_t sig[64];
  id::Sign(sig, key, id::RequestMessage("claim", nick, pub, now, salt, ""));
  return "op=claim\nnick=" + nick + "\npubkey=" + pub + "\ntime=" + std::to_string(now) + "\nsalt=" + salt +
         "\nsig=" + id::ToHex(sig, sizeof(sig)) + "\n";
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
#if defined(_WIN32)
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
#endif
  auto finished = std::make_shared<std::atomic<bool>>(false);
  std::thread([finished] {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(90);
    while (!finished->load() && std::chrono::steady_clock::now() < end)
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (!finished->load()) {
      std::fprintf(stderr, "FAIL: master admin test timed out\n");
      std::_Exit(1);
    }
  }).detach();

  const fs::path root = fs::temp_directory_path() /
      ("larecomp_master_admin_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root);
  const fs::path data = root / "data";
  const uint16_t port = FreePortForBoth();
  uint16_t admin = FreePortForBoth();
  while (admin == port) admin = FreePortForBoth();
  Check(port != 0 && admin != 0 && admin != port, "found loopback ports");
  if (!port || !admin || admin == port) return 1;
  const std::vector<std::string> base = {"larecomp_master_server", "--port", std::to_string(port), "--bind", "127.0.0.1",
                                         "--data-dir", data.string(), "--transfer-hold-sec", "0"};

  // 1. Off unless asked for.
  {
    Run run;
    run.Start(base);
    Check(WaitStatus(port), "master starts without the admin option");
    Check(!Raw(admin, "GET", "/", {AdminHost(admin)}).ok, "nothing listens on the admin port by default");
    Check(!fs::exists(data / "master_admin.key"), "no admin key file is made while the panel is off");
    const Reply root_page = Raw(port, "GET", "/", {"Host: 127.0.0.1"});
    Check(root_page.status == 200 && !Has(root_page.head, "text/html") && !Has(root_page.body, "<html"),
          "the public port serves its plain-text page, not the panel");
    Check(Raw(port, "GET", "/api/state", {"Host: 127.0.0.1"}).status == 404, "the public port has no /api/state");
    run.Stop();
  }

  // 2. On, with a relay to hide.
  FakeRelay relay;
  Check(relay.Open("<img src=x onerror=alert(1)>"), "fake relay opened");
  const std::string relay_key = "127.0.0.1:" + std::to_string(relay.port);
  uint8_t reserved_seed[32] = {42}, reserved_other_seed[32] = {43};
  const id::KeyPair reserved_key = id::KeyPairFromSeed(reserved_seed);
  const id::KeyPair reserved_other = id::KeyPairFromSeed(reserved_other_seed);
  {
    std::ofstream out(data / "master_reserved_names.txt", std::ios::binary | std::ios::trunc);
    out << "ReservedOne\nReservedKeyed\t" << id::Fingerprint(reserved_key.pub) << "\n"
        << "ReservedOther\t" << id::Fingerprint(reserved_other.pub) << "\n";
  }
  std::vector<std::string> with_admin = base;
  with_admin.push_back("--admin-port");
  with_admin.push_back(std::to_string(admin));
  std::string key;
  {
    Run run;
    run.Start(with_admin);
    Check(WaitStatus(port), "master starts with --admin-port");
    key = ReadAll(data / "master_admin.key");
    while (!key.empty() && (key.back() == '\n' || key.back() == '\r')) key.pop_back();
    Check(key.size() == 32 && key.find_first_not_of("0123456789abcdef") == std::string::npos,
          "the admin key is 32 hex characters in master_admin.key");
    const std::string H = AdminHost(admin), O = AdminOrigin(admin), K = "X-Panel-Key: " + key;

    const Reply page = Raw(admin, "GET", "/", {H});
    Check(page.status == 200 && Has(page.head, "text/html") && Has(page.body, "Master server"), "the admin port serves the page");
    Check(Has(page.head, "Content-Security-Policy: default-src 'none'") && Has(page.head, "frame-ancestors 'none'") &&
              Has(page.head, "X-Content-Type-Options: nosniff"),
          "the page carries the restrictive CSP");
    Check(!Has(page.body, "<img src=x"), "the page itself holds no relay text");
    Check(!Has(Raw(port, "GET", "/", {"Host: 127.0.0.1"}).body, "<html"), "the public port never serves the panel page");
    Check(Raw(port, "GET", "/api/state", {"Host: 127.0.0.1", K}).status == 404, "the public port never serves the panel API");
    Check(Raw(port, "POST", "/api/hide", {"Host: 127.0.0.1", K, "Origin: http://127.0.0.1"}, "relay=" + relay_key).status == 404,
          "the public port refuses the panel's actions");
    Check(!Raw(admin, "GET", "/api/state", {H, K}, {}, 0x7f000002).ok, "the admin listener is bound to 127.0.0.1 only");

    Check(Raw(admin, "GET", "/api/state", {H}).status == 401, "no key: refused");
    Check(Raw(admin, "GET", "/api/state", {H, "X-Panel-Key: " + std::string(32, '0')}).status == 401, "wrong key: refused");
    Check(Raw(admin, "GET", "/api/state", {H, "X-Panel-Key: " + key.substr(0, 31)}).status == 401, "short key: refused");
    Check(Raw(admin, "GET", "/api/state?key=" + key, {H}).status == 401, "the key is not read from the address");
    Check(Raw(admin, "GET", "/api/state", {"Host: evil.example:" + std::to_string(admin), K}).status == 403, "foreign Host name: refused");
    Check(Raw(admin, "GET", "/api/state", {"Host: 127.0.0.1", K}).status == 403, "Host without the admin port: refused");
    Check(Raw(admin, "GET", "/api/state", {H, K, "Origin: http://evil.example"}).status == 403, "foreign Origin on a read: refused");
    Check(Raw(admin, "POST", "/api/hide", {H, K}, "relay=" + relay_key).status == 403, "POST without Origin: refused");
    Check(Raw(admin, "POST", "/api/hide", {H, K, "Origin: http://evil.example"}, "relay=" + relay_key).status == 403, "POST from another site: refused");
    Check(Raw(admin, "POST", "/api/hide", {H, "Origin: http://127.0.0.1:" + std::to_string(admin)}, "relay=" + relay_key).status == 401,
          "POST without the key: refused");
    Check(Raw(admin, "GET", "/api/hide", {H, K}).status == 405, "hide is POST only");

    relay.Announce(port);
    Check(WaitServers(port, relay_key, true), "the relay is listed after its proof");
    const Reply state = Raw(admin, "GET", "/api/state", {H, K});
    Check(state.status == 200 && Has(state.head, "application/json") && Has(state.head, "Cache-Control: no-store"), "state is JSON, not cached");
    Check(Has(state.body, "\"k\":\"" + relay_key + "\"") && Has(state.body, "\"name\":\"<img src=x onerror=alert(1)>\""),
          "the hostile relay name is data in the JSON, with its quotes intact");
    Check(Has(state.body, "\"hidden\":false") && Has(state.body, "\"answers_accepted\":1") && Has(state.body, "\"announce\":{\"received\":1"),
          "state counts the announce and the accepted proof");

    // Nicks: read only.
    uint8_t seed[32];
    id::RandomBytes(seed, sizeof(seed));
    const id::KeyPair nick_key = id::KeyPairFromSeed(seed);
    const Reply claim = Raw(port, "POST", "/identity/v1", {"Host: 127.0.0.1"}, ClaimRequest(nick_key, "AdminTest"));
    Check(Has(claim.body, "status=ok"), "a nick is registered through the public port");
    const Reply look = Raw(admin, "GET", "/api/nick?name=admintest", {H, K});
    Check(look.status == 200 && Has(look.body, "\"found\":true") && Has(look.body, "\"display\":\"AdminTest\"") && Has(look.body, "\"fingerprint\":\""),
          "a nick lookup finds it by any letter case");
    Check(!Has(look.body, id::ToHex(nick_key.pub, 32)) && !Has(look.body, "recovery") && !Has(look.body, "ticket"),
          "the lookup shows no public key, recovery data or ticket");
    Check(Has(Raw(admin, "GET", "/api/nick?name=NoSuchNick", {H, K}).body, "\"found\":false"), "an unknown nick reads found:false");
    Check(Raw(admin, "POST", "/api/nick", {H, K, O}, "name=AdminTest").status == 405, "the lookup cannot be used to change a nick");
    Check(Raw(admin, "POST", "/api/release", {H, K, O}, "nick=AdminTest").status == 404, "there is no release action");
    Check(Raw(admin, "GET", "/api/state", {H, K}).body.find("\"nicks\":1") != std::string::npos, "state counts the nick");
    const Reply reserved_claim =
        Raw(port, "POST", "/identity/v1", {"Host: 127.0.0.1"}, ClaimRequest(reserved_key, "ReservedKeyed"));
    Check(Has(reserved_claim.body, "status=ok"), "a reserved nick is registered by its listed key");
    const Reply reserved_unregistered = Raw(admin, "GET", "/api/nick?name=ReservedOne", {H, K});
    Check(reserved_unregistered.status == 200 && Has(reserved_unregistered.body, "\"found\":false") &&
              Has(reserved_unregistered.body, "\"reserved\":true") &&
              !Has(reserved_unregistered.body, "fingerprint") &&
              !Has(reserved_unregistered.body, "owner"),
          "the admin lookup shows a reserved name as reserved, with no owner or key");
    const Reply reserved_keyed = Raw(admin, "GET", "/api/nick?name=ReservedKeyed", {H, K});
    Check(reserved_keyed.status == 200 && Has(reserved_keyed.body, "\"found\":true") &&
              Has(reserved_keyed.body, "\"reserved\":true"),
          "the admin lookup shows a registered reserved name as reserved too");
    const Reply reserved_other_lookup = Raw(admin, "GET", "/api/nick?name=ReservedOther", {H, K});
    Check(reserved_other_lookup.status == 200 && Has(reserved_other_lookup.body, "\"reserved\":true") &&
              !Has(reserved_other_lookup.body, "fingerprint") &&
              !Has(reserved_other_lookup.body, id::Fingerprint(reserved_other.pub)) &&
              !Has(reserved_other_lookup.body, "owner"),
          "the admin lookup of a reserved name does not expose its listed fingerprint or owner");
    const Reply reserved_state = Raw(admin, "GET", "/api/state", {H, K});
    Check(reserved_state.status == 200 && Has(reserved_state.body, "\"reserved\":3"),
          "the admin state counts reserved names");
    Check(Has(page.body, "r.reserved") && Has(page.body, "'Reserved name'"),
          "the admin page renders reserved names as reserved");

    // Hide.
    Check(Raw(admin, "POST", "/api/hide", {H, K, O}, "relay=<script>").status == 400, "a malformed relay name is refused");
    const Reply hide = Raw(admin, "POST", "/api/hide", {H, K, O}, "relay=" + relay_key);
    Check(hide.status == 200 && Has(hide.body, "\"ok\":true"), "hide is accepted");
    Check(WaitServers(port, relay_key, false), "a hidden relay leaves the public list");
    Check(Has(Raw(admin, "GET", "/api/state", {H, K}).body, "\"hidden\":true"), "the panel still lists it, as hidden");
    Check(Has(ReadAll(data / "master_hidden_relays.txt"), relay_key), "the hidden list is on disk");
    Check(!fs::exists(data / "master_hidden_relays.txt.tmp"), "no temporary file is left behind");
    run.Stop();
  }

  // 3. A restart keeps it hidden; showing it again puts it back.
  {
    Run run;
    run.Start(with_admin);
    Check(WaitStatus(port), "master restarts");
    const std::string H = AdminHost(admin), O = AdminOrigin(admin), K = "X-Panel-Key: " + key;
    Check(ReadAll(data / "master_admin.key").find(key) == 0, "the admin key survives a restart");
    relay.Announce(port);
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    bool listed_hidden = false;
    while (std::chrono::steady_clock::now() < end && !listed_hidden) {
      const Reply s = Raw(admin, "GET", "/api/state", {H, K});
      listed_hidden = Has(s.body, "\"k\":\"" + relay_key + "\"") && Has(s.body, "\"hidden\":true");
      if (!listed_hidden) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    Check(listed_hidden, "after a restart the relay is listed as hidden in the panel");
    Check(!Has(Raw(port, "GET", "/servers", {"Host: 127.0.0.1"}).body, relay_key), "and is still absent from the public list");
    Check(Raw(admin, "POST", "/api/unhide", {H, K, O}, "relay=" + relay_key).status == 200, "unhide is accepted");
    Check(WaitServers(port, relay_key, true), "a shown relay is in the public list again");
    Check(!Has(ReadAll(data / "master_hidden_relays.txt"), relay_key), "the hidden list on disk no longer holds it");
    run.Stop();
  }

  // 4. A bad port is refused.
  {
    char exe[] = "larecomp_master_server", flag[] = "--admin-port", zero[] = "0";
    char* args[] = {exe, flag, zero};
    Check(larecomp_master_program_main(3, args) == 2, "--admin-port 0 exits 2");
  }

  fs::remove_all(root);
  *finished = true;
  std::printf("master admin: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures ? 1 : 0;
}

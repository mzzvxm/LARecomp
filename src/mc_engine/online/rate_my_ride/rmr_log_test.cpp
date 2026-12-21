// Standalone: clang++ -std=c++20 -pthread rmr_log_test.cpp rmr_net.cpp rmr_protocol.cpp
// rmr_store.cpp ../leaderboards/lb_store.cpp ../leaderboards/lb_protocol.cpp
// ../tournament_schedule.cpp ../tournament_awards.cpp -o rmr_log_test
// On Windows link ws2_32 instead of -pthread.
#define main larecomp_rmr_program_main
#include "rmr_server_main.cpp"
#undef main
#include "../test_log_capture.h"

#include <cerrno>
#include <chrono>
#include <thread>

int main() {
#ifdef _WIN32
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
#endif
  using namespace std::chrono;
  const auto dir = std::filesystem::temp_directory_path() /
      ("larecomp_rmr_log_" + std::to_string(steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(dir);
  auto probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(0x7f000001);
  socklen_t len = sizeof(addr);
  if (bind(probe, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
      getsockname(probe, reinterpret_cast<sockaddr*>(&addr), &len) != 0) return 1;
#ifdef _WIN32
  closesocket(probe);
#else
  close(probe);
#endif
  std::string port = std::to_string(ntohs(addr.sin_port));
  std::string data = dir.string();
  char exe[] = "larecomp_rmr_server", port_flag[] = "--port", bind_flag[] = "--bind";
  char localhost[] = "127.0.0.1", data_flag[] = "--data";
  char* args[] = {exe, port_flag, port.data(), bind_flag, localhost, data_flag, data.data()};
  TestLogCapture capture(dir / "server.log");
  if (!capture.good()) return 1;
  std::atomic<int> result{-1};
  g_stop = false;
  std::thread server([&] { result = larecomp_rmr_program_main(7, args); });
  rmr::Request request; request.op = rmr::Op::kTableSize;
  rmr::net::PostResult reply;
  const auto deadline = steady_clock::now() + seconds(8);
  while (steady_clock::now() < deadline && result.load() == -1) {
    reply = rmr::net::Post("127.0.0.1", ntohs(addr.sin_port), rmr::kHttpPath,
                           rmr::EncodeRequest(request), 500, 500);
    if (reply.transport_ok) break;
    std::this_thread::sleep_for(milliseconds(20));
  }
  g_stop = true;
  const auto stop_deadline = steady_clock::now() + seconds(8);
  while (result.load() == -1 && steady_clock::now() < stop_deadline)
    std::this_thread::sleep_for(milliseconds(20));
  if (result.load() == -1) {
    std::fprintf(stderr, "FAIL: Rate My Ride listener did not stop\n");
    std::_Exit(1);
  }
  server.join();
  std::string key_for_log_check;
  bool admin_ok = false;
  bool folded_calls_ok = false;
  {
    rmr::Store admin_store(dir / "admin-rmr");
    lb::Store admin_boards(dir / "admin-lb");
    std::string error;
    if (admin_store.Open(&error) && admin_boards.Open(&error)) {
      rmr::Request upload;
      upload.op = rmr::Op::kUpload;
      upload.token[0] = 0x74;
      upload.gamertag = "LogAdmin";
      upload.files = {{1, 2, 3}};
      if (admin_store.Handle(upload).err == rmr::kOk) {
        char owner_hex[32];
        std::snprintf(owner_hex, sizeof(owner_hex), "%016llX",
                      static_cast<unsigned long long>(
                          rmr::OwnerKeyFromToken(upload.token)));
        AbuseRuntime abuse;
        rmr::net::HttpRequest admin_req;
        admin_req.method = "POST";
        admin_req.path = std::string("/admin/v1?action=key-hex&owner=") + owner_hex;
        admin_req.headers = {{"X-Admin-Key", "test-admin-key"}};
        admin_req.peer = "127.0.0.1:5555";
        rmr::net::HttpResponse admin_res;
        const auto audit_path = dir / "admin-audit.log";
        HandleRmrHttp(admin_req, admin_res, admin_store, admin_boards, false, 4321,
                      "test-admin-key", abuse, audit_path);
        const std::string key = rmr::TokenKeyHex(upload.token);
        const std::string body(admin_res.body.begin(), admin_res.body.end());
        std::ifstream audit_in(audit_path, std::ios::binary);
        const std::string audit((std::istreambuf_iterator<char>(audit_in)),
                                std::istreambuf_iterator<char>());
        admin_ok = admin_res.status == 200 &&
                   body.find("\"key\":\"" + key + "\"") != std::string::npos &&
                   audit.find(key) != std::string::npos;
        key_for_log_check = key;
      }
    }
  }
  {
    namespace ab = larecomp::online::abuse;
    int64_t fake_ms = 1'700'000'000'000;
    auto fclock = [&] { return fake_ms; };
    ab::LimiterOptions folded_options = DefaultRmrAbuseOptions();
    folded_options.policies[static_cast<size_t>(ab::BucketClass::kRead)] = {0.1, 1.0, false};
    AbuseRuntime folded_abuse(folded_options, {}, fclock, fclock);
    rmr::Store folded_store(dir / "folded-rmr");
    lb::Store folded_boards(dir / "folded-lb");
    std::string error;
    if (folded_store.Open(&error) && folded_boards.Open(&error)) {
      auto call = [&] {
        rmr::Request request;
        request.op = rmr::Op::kTableSize;
        request.token[0] = 0x75;
        rmr::net::HttpRequest q;
        q.method = "POST";
        q.path = rmr::kHttpPath;
        q.peer = "198.51.100.77:5555";
        q.body = rmr::EncodeRequest(request);
        rmr::net::HttpResponse res;
        HandleRmrHttp(q, res, folded_store, folded_boards, false, 4321, "", folded_abuse, {});
      };
      call();
      call();
      call();
      fake_ms += 6000;
      call();
      folded_calls_ok = folded_abuse.limiter.AllowedCount(ab::BucketClass::kRead) == 1 &&
                        folded_abuse.limiter.DropCount(ab::BucketClass::kRead) == 3;
    }
  }
  const std::string log = capture.Finish();
  if (!admin_ok)
    std::printf("FAIL: admin key-hex reply and audit log carry the pinned key\n");
  if (!key_for_log_check.empty() && log.find(key_for_log_check) != std::string::npos)
    std::printf("FAIL: service log omits the admin key hex\n");
  if (!folded_calls_ok ||
      log.find("rate service=rmr class=read addr=198.51.100.x count=2") == std::string::npos)
    std::printf("FAIL: refusal log line carries the folded suppressed count\n");
  bool ok = reply.transport_ok && reply.status == 200 && result.load() == 0 &&
      log.find("127.0.0.x  table_size") != std::string::npos &&
      log.find("127.0.0.1:") == std::string::npos &&
      log.find("bind: 127.0.0.1") != std::string::npos &&
      admin_ok && log.find("admin key-hex ok: owner pin") != std::string::npos &&
      (key_for_log_check.empty() || log.find(key_for_log_check) == std::string::npos) &&
      folded_calls_ok &&
      log.find("rate service=rmr class=read addr=198.51.100.x count=2") != std::string::npos;
  auto occupied = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in local{}; local.sin_family = AF_INET; local.sin_addr.s_addr = htonl(0x7f000001);
  socklen_t local_len = sizeof(local);
  bool conflict = occupied != static_cast<decltype(occupied)>(-1) &&
                  bind(occupied, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == 0 &&
                  listen(occupied, 1) == 0 && getsockname(occupied, reinterpret_cast<sockaddr*>(&local), &local_len) == 0;
  std::atomic<bool> stop{true};
  std::string error;
  if (conflict) {
    const auto used_port = ntohs(local.sin_port);
#ifdef _WIN32
    const int address_in_use = WSAEADDRINUSE;
#else
    const int address_in_use = EADDRINUSE;
#endif
    conflict = !rmr::net::Serve(used_port, [](const auto&, auto&) {}, stop, &error, 0x7f000001) &&
               error.find("127.0.0.1:" + std::to_string(used_port)) != std::string::npos &&
               error.find("(" + std::to_string(address_in_use) + ")") != std::string::npos;
  }
#ifdef _WIN32
  if (occupied != INVALID_SOCKET) closesocket(occupied);
#else
  if (occupied >= 0) close(occupied);
#endif
  if (!conflict) std::printf("FAIL: listener error includes its address, port and error code\n");
  ok = ok && conflict;
  std::filesystem::remove_all(dir);
  if (!ok) std::printf("FAIL: real Rate My Ride log masks the client and shows the listener\n");
  std::printf("Rate My Ride log: %s\n", ok ? "passed" : "failed");
  return ok ? 0 : 1;
}

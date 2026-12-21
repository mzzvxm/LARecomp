// Standalone, from this folder: clang++ -std=c++20 -pthread online_server_compat_test.cpp
// master_server/identity_registry.cpp rate_my_ride/rmr_net.cpp rate_my_ride/rmr_protocol.cpp
// rate_my_ride/rmr_store.cpp leaderboards/lb_protocol.cpp leaderboards/lb_store.cpp
// tournament_schedule.cpp tournament_awards.cpp ../../../thirdparty/monocypher/monocypher.c
// -o online_server_compat_test  (Windows: link ws2_32 instead of -pthread).
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
static std::string g_test_module;
static DWORD WINAPI TestModuleName(HMODULE, LPSTR buffer, DWORD size) {
  if (g_test_module.size() >= size) return 0;
  std::memcpy(buffer, g_test_module.c_str(), g_test_module.size() + 1);
  return static_cast<DWORD>(g_test_module.size());
}
#define GetModuleFileNameA TestModuleName
#endif
#define main larecomp_master_program_main
#include "master_server/master_server_main.cpp"
#undef main
#ifdef _WIN32
#undef GetModuleFileNameA
#endif

#include "leaderboards/lb_store.h"
#include "rate_my_ride/rmr_store.h"
#include "test_log_capture.h"
#include <filesystem>

namespace fs = std::filesystem;

// Hold each TCP candidate until the other listener has a distinct port.
// In particular, closing a rejected candidate can let bind(0) pick it again.
struct TestPorts {
  std::vector<socket_t> sockets;
  const char* operation = "";
  int error = 0;

  ~TestPorts() {
    for (socket_t s : sockets) MASTER_CLOSESOCK(s);
  }

  uint16_t Bind(int type, uint16_t port) {
    auto failed = [&](const char* step) -> uint16_t {
#ifdef _WIN32
      error = WSAGetLastError();
#else
      error = errno;
#endif
      operation = step;
      return 0;
    };
    socket_t s = socket(AF_INET, type, 0);
    if (s == INVALID_SOCKET) return failed(type == SOCK_STREAM ? "TCP socket" : "UDP socket");
    sockets.push_back(s);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7f000001);
    addr.sin_port = htons(port);
    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0)
      return failed(type == SOCK_STREAM ? "TCP bind" : "UDP bind");
    socklen_t size = sizeof(addr);
    if (getsockname(s, reinterpret_cast<sockaddr*>(&addr), &size) != 0)
      return failed(type == SOCK_STREAM ? "TCP getsockname" : "UDP getsockname");
    return ntohs(addr.sin_port);
  }

  uint16_t MasterCandidate(uint16_t candidate) {
    const uint16_t port = Bind(SOCK_STREAM, candidate);
    return port ? Bind(SOCK_DGRAM, port) : 0;
  }

  uint16_t MasterPort() {
    for (int i = 0; i < 64; ++i) {
      if (const uint16_t port = MasterCandidate(0)) return port;
#ifdef _WIN32
      if (error != WSAEADDRINUSE && error != WSAEACCES) break;
#else
      if (error != EADDRINUSE) break;
#endif
    }
    return 0;
  }
};

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  struct WatchdogState {
    std::atomic<const char*> stage{"starting"};
    std::atomic<bool> finished{false};
  };
  auto watchdog_state = std::make_shared<WatchdogState>();
  auto& stage = watchdog_state->stage;
  auto& finished = watchdog_state->finished;
  auto set_stage = [&](const char* next) {
    stage = next;
    std::printf("compatibility: %s\n", next);
  };
  set_stage("starting");
  std::thread watchdog([watchdog_state] {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!watchdog_state->finished.load() && std::chrono::steady_clock::now() < end)
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (!watchdog_state->finished.load()) {
      std::fprintf(stderr, "FAIL: compatibility test timed out during %s\n", watchdog_state->stage.load());
      std::fflush(stderr);
      std::_Exit(1);
    }
  });
  watchdog.detach();
#ifdef _WIN32
  WSADATA wsa;
  if (const int error = WSAStartup(MAKEWORD(2, 2), &wsa)) {
    std::fprintf(stderr, "FAIL: compatibility WSAStartup returned %d\n", error);
    return 1;
  }
#endif
  int failures = 0;
  auto check = [&](bool ok, const char* name) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", name); ++failures; }
  };
  {
    TestPorts probe;
    const uint16_t occupied = probe.Bind(SOCK_DGRAM, 0);
    check(occupied && !probe.MasterCandidate(occupied), "master rejects a port occupied on UDP");
  }
  const fs::path dir = fs::temp_directory_path() /
      ("larecomp_server_compat_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(dir);
  {
    TestLogCapture capture(dir / "master.log");
    if (std::getenv("LARECOMP_TEST_CAPTURE_FAILURE")) check(false, "diagnostic while stdout captured");
    check(capture.good(), "capture master log");
    Listing listing;
    listing.name = "test relay";
    listing.verified_ms = 1;
    g_listed["127.0.0.1:31000"] = listing;
    Expire(int64_t(br::kListingTtlSec) * 1000 + 2);
    const std::string log = capture.Finish();
    check(log.find("unlisted 127.0.0.x") != std::string::npos &&
              log.find("127.0.0.1:31000") == std::string::npos,
          "master expiration log masks the relay address");
    check(LogRelayAddress("relay.example:31000") == "relay.example:31000",
          "master retains public relay host names in logs");
  }
  const std::string module = (dir / "master.exe").string();
#ifdef _WIN32
  g_test_module = module;
#endif
  {
  set_stage("reserving master and ride ports");
  uint16_t master_port, ride_port;
  {
    TestPorts ports;
    master_port = ports.MasterPort();
    ride_port = master_port ? ports.Bind(SOCK_STREAM, 0) : 0;
    if (!master_port || !ride_port || master_port == ride_port) {
      std::fprintf(stderr, "FAIL: %s port selection at %s (socket error %d, master=%u ride=%u)\n",
                   master_port ? "ride TCP" : "master TCP/UDP", ports.operation, ports.error,
                   unsigned(master_port), unsigned(ride_port));
      fs::remove_all(dir);
      return 1;
    }
    TestPorts probe;
    check(!probe.Bind(SOCK_DGRAM, master_port), "master UDP port stays reserved");
    check(!probe.Bind(SOCK_STREAM, master_port) && !probe.Bind(SOCK_STREAM, ride_port),
          "both TCP ports stay reserved until selection finishes");
  }
  std::string port_text = std::to_string(master_port);
  std::string bind = "127.0.0.1";
  char port_flag[] = "--port", bind_flag[] = "--bind";
  char* args[] = {const_cast<char*>(module.c_str()), port_flag, port_text.data(), bind_flag, bind.data()};
  std::atomic<int> master_result{-1};
  g_stop = false;
  std::thread master([&] { master_result = larecomp_master_program_main(5, args); });

  rmr::Store rides(dir / "rides");
  lb::Store boards(dir / "boards");
  std::string error;
  const bool opened = rides.Open(&error) && boards.Open(&error);
  check(opened, "open synthetic stores");
  rides.AttachBoards(&boards);
  std::atomic<bool> ride_stop{false};
  std::atomic<int> ride_result{-1};
  std::thread ride_server([&] {
    const bool served = rmr::net::Serve(ride_port, [&](const auto& req, auto& resp) {
      if (req.path == rmr::kHttpPath) resp.body = rides.HandleWire(req.body);
      else if (req.path == lb::kHttpPath) resp.body = boards.HandleWire(req.body);
      else resp.status = 404;
    }, ride_stop, &error, 0x7f000001);
    ride_result = served ? 0 : 1;
  });
  auto post = [](uint16_t port, const char* path, const std::vector<uint8_t>& bytes) {
    return rmr::net::Post("127.0.0.1", port, path, bytes, 500, 2000);
  };
  set_stage("waiting for master listener");
  rmr::net::PostResult list;
  const auto master_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(9);
  while (std::chrono::steady_clock::now() < master_deadline && master_result.load() == -1) {
    list = post(master_port, "/servers", {});
    if (list.transport_ok) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  check(list.transport_ok && list.status == 200 && list.body.empty(), "game HTTP client reads master list");
  set_stage("waiting for ride listener");
  rmr::net::PostResult ready;
  const auto ride_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(9);
  while (std::chrono::steady_clock::now() < ride_deadline && ride_result.load() == -1) {
    ready = post(ride_port, "/", {});
    if (ready.transport_ok) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  check(ready.transport_ok && ready.status == 404 && ride_result.load() == -1,
        "ride Serve starts successfully");
  set_stage("uploading ride");
  rmr::Request upload;
  upload.op = rmr::Op::kUpload; upload.gamertag = "Driver"; upload.files = {{1, 2, 3}};
  const auto uploaded = post(ride_port, rmr::kHttpPath, rmr::EncodeRequest(upload));
  rmr::Response ride;
  check(uploaded.status == 200 && rmr::DecodeResponse(uploaded.body, ride) &&
            ride.err == rmr::kOk && ride.records.size() == 1, "game codec uploads a ride");
  set_stage("rating ride");
  rmr::Request rate;
  rate.op = rmr::Op::kRate; rate.token[0] = 1; rate.rating = 8;
  rate.record_id = ride.records.empty() ? 0 : ride.records[0].id;
  auto rated = post(ride_port, rmr::kHttpPath, rmr::EncodeRequest(rate));
  rmr::Response rating;
  check(rated.status == 200 && rmr::DecodeResponse(rated.body, rating) && rating.err == rmr::kOk &&
            rating.num_ratings == 1, "game codec rates a ride");
  set_stage("writing and reading leaderboard");
  lb::Request write;
  write.op = lb::Op::kWrite; write.view = 1; write.gamertag = "Driver";
  write.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, 123}};
  auto written = post(ride_port, lb::kHttpPath, lb::EncodeRequest(write));
  lb::Response board;
  check(written.status == 200 && lb::DecodeResponse(written.body, board) && board.err == lb::kOk,
        "game codec writes leaderboard");
  lb::Request read;
  read.op = lb::Op::kByRank; read.view = 1; read.count = 1;
  auto fetched = post(ride_port, lb::kHttpPath, lb::EncodeRequest(read));
  check(fetched.status == 200 && lb::DecodeResponse(fetched.body, board) && board.err == lb::kOk &&
            board.rows.size() == 1 && board.rows[0].rating == 123, "game codec reads leaderboard");
  lb::Request fill = write;
  fill.columns.clear();
  for (uint16_t attr = 1; attr <= 63; ++attr)
    fill.columns.push_back({attr, lb::kTypeInt64, lb::kAggLast, attr});
  auto filled = post(ride_port, lb::kHttpPath, lb::EncodeRequest(fill));
  check(filled.status == 200 && lb::DecodeResponse(filled.body, board) && board.err == lb::kOk,
        "game codec fills leaderboard row");
  lb::Request overflow = write;
  overflow.columns = {{lb::kAttrRating, lb::kTypeInt64, lb::kAggLast, 999},
                      {64, lb::kTypeInt64, lb::kAggLast, 1}};
  auto refused = post(ride_port, lb::kHttpPath, lb::EncodeRequest(overflow));
  check(refused.status == 200 && lb::DecodeResponse(refused.body, board) &&
            board.err == lb::kInvalidArgs, "overfull write returns a protocol error over HTTP 200");
  fetched = post(ride_port, lb::kHttpPath, lb::EncodeRequest(read));
  check(fetched.status == 200 && lb::DecodeResponse(fetched.body, board) &&
            board.rows.size() == 1 && board.rows[0].rating == 123,
        "refused write leaves the leaderboard row unchanged");
  set_stage("stopping servers");
  ride_stop = true;
  g_stop = true;
  g_resolve_cv.notify_all();
  const auto stop_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(9);
  while ((ride_result.load() == -1 || master_result.load() == -1) &&
         std::chrono::steady_clock::now() < stop_deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  if (ride_result.load() == -1 || master_result.load() == -1) {
    std::fprintf(stderr, "FAIL: servers did not stop within 9 seconds\n");
    std::fflush(stderr);
    std::_Exit(1);
  }
  ride_server.join();
  master.join();
  check(master_result == 0 && error.empty(), "servers shut down cleanly");
  }
  fs::remove_all(dir);
  std::printf("online client compatibility: %d failure(s)\n", failures);
  finished = true;
  return failures ? 1 : 0;
}

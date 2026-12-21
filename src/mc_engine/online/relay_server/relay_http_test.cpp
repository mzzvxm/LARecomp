// Standalone, from this folder: clang++ -std=c++20 -pthread relay_http_test.cpp
// ../../../../thirdparty/monocypher/monocypher.c -o relay_http_test
// On Windows link ws2_32 instead of -pthread.
// Exercise the actual relay HTTP listener in this process; it is intentionally
// detached because the production relay's listener lives for the process lifetime.
#define main larecomp_relay_program_main
#include "relay_server.cpp"
#undef main
#include "../test_log_capture.h"
#include "../test_host_env.h"

static socket_t TestConnect(uint16_t port, uint32_t source = 0, int receive_buffer = 0) {
  socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s != INVALID_SOCKET && receive_buffer &&
      setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&receive_buffer), sizeof(receive_buffer)) != 0) {
    LARECOMP_CLOSESOCK(s);
    return INVALID_SOCKET;
  }
  if (source) {
    sockaddr_in local{}; local.sin_family = AF_INET; local.sin_addr.s_addr = htonl(source);
    if (s == INVALID_SOCKET || bind(s, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
      if (s != INVALID_SOCKET) LARECOMP_CLOSESOCK(s);
      return INVALID_SOCKET;
    }
  }
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  addr.sin_addr.s_addr = htonl(0x7f000001);
  if (s == INVALID_SOCKET || connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    if (s != INVALID_SOCKET) LARECOMP_CLOSESOCK(s);
    return INVALID_SOCKET;
  }
  return s;
}

static std::string TestReadUntil(socket_t s, http::Deadline deadline) {
  std::string result;
  while (result.find("\r\n\r\n") == std::string::npos && http::Ready(s, false, deadline)) {
    char buf[512];
    const int n = recv(s, buf, sizeof(buf), 0);
    if (n <= 0) break;
    result.append(buf, n);
  }
  return result;
}

static std::string TestRead(socket_t s, int seconds) {
  return TestReadUntil(s, http::Clock::now() + std::chrono::seconds(seconds));
}

static socket_t TestConnectUntil(uint16_t port, http::Deadline deadline) {
  socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_port = htons(port);
  addr.sin_addr.s_addr = htonl(0x7f000001);
  if (s == INVALID_SOCKET || !http::Nonblocking(s)) {
    if (s != INVALID_SOCKET) LARECOMP_CLOSESOCK(s);
    return INVALID_SOCKET;
  }
  if (connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    int error = 0;
    socklen_t size = sizeof(error);
    if (!http::Ready(s, true, deadline) ||
        getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size) != 0 || error) {
      LARECOMP_CLOSESOCK(s);
      return INVALID_SOCKET;
    }
  }
  return s;
}

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
#endif
  int failures = 0;
  auto check = [&](bool ok, const char* name) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", name); ++failures; }
  };
  {
    using namespace std::chrono_literals;
    auto ready = [](socket_t, bool, http::Deadline) { return 1; };
    auto blocked = [] {
#ifdef _WIN32
      WSASetLastError(WSAEWOULDBLOCK);
#else
      errno = EAGAIN;
#endif
      return -1;
    };
    int calls = 0;
    std::string received;
    auto write = [&](socket_t, const char* data, int count, int) {
      if (++calls == 2) return blocked();
      if (calls == 1) count = 2;
      received.append(data, count);
      return count;
    };
    check(SendWithShutdown(INVALID_SOCKET, "abcd", 4, http::Clock::now() + 2s, 1s, ready, write) &&
              calls == 3 && received == "abcd",
          "relay resumes at the unsent byte after a writable socket would block");
    calls = 0;
    auto stalled = [&](socket_t, const char*, int, int) { ++calls; return blocked(); };
    const auto start = http::Clock::now();
    check(!SendWithShutdown(INVALID_SOCKET, "x", 1, start + 2s, 80ms, ready, stalled) &&
              calls > 1 && calls <= 17 && http::Clock::now() - start >= 80ms &&
              http::Clock::now() - start < 1s,
          "persistent would-block retries are bounded by the idle deadline without spinning");

    int writes = 0;
    auto record = [&](socket_t, const char*, int count, int) { ++writes; return count; };
    auto stop = [](socket_t, bool, http::Deadline) {
      g_shutting_down.store(true);
      return 1;
    };
    const bool sent = SendWithShutdown(INVALID_SOCKET, "x", 1, http::Clock::now() + 2s, 1s, stop, record);
    g_shutting_down.store(false);
    check(!sent && writes == 0, "shutdown during a writable wait prevents the final write");
    auto late = [](socket_t, bool, http::Deadline until) {
      std::this_thread::sleep_until(until);
      return 1;
    };
    check(!SendWithShutdown(INVALID_SOCKET, "x", 1, http::Clock::now() + 20ms, 1s, late, record) &&
              writes == 0, "absolute deadline during a writable wait prevents the final write");
    check(!SendWithShutdown(INVALID_SOCKET, "x", 1, http::Clock::now() + 2s, 20ms, late, record) &&
              writes == 0, "idle deadline during a writable wait prevents the final write");
  }
  socket_t probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in addr{};
  addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(0x7f000001);
  if (probe == INVALID_SOCKET || bind(probe, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) return 1;
  socklen_t len = sizeof(addr);
  if (getsockname(probe, reinterpret_cast<sockaddr*>(&addr), &len) != 0) return 1;
  const uint16_t port = ntohs(addr.sin_port);
  LARECOMP_CLOSESOCK(probe);
  g_token = "local-test-token";
  const fs::path log_path = fs::temp_directory_path() /
      ("larecomp_relay_log_" + std::to_string(http::Clock::now().time_since_epoch().count()));
  TestLogCapture capture(log_path);
  if (std::getenv("LARECOMP_TEST_CAPTURE_FAILURE")) check(false, "diagnostic while stdout captured");
  check(capture.good(), "capture relay log");
  std::thread(HttpServer, port, htonl(0x7f000001), 16).detach();
  for (int i = 0; i < 100 && !g_http_bound; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  check(g_http_bound, "relay HTTP listener starts on loopback");
  socket_t slow = TestConnect(port);
  if (slow != INVALID_SOCKET) send(slow, "GET / HTTP/1.1\r\n", 16, 0);
  socket_t other = TestConnect(port);
  const std::string request = "GET /mods/manifest HTTP/1.1\r\nHost: localhost\r\n\r\n";
  if (other != INVALID_SOCKET) send(other, request.data(), static_cast<int>(request.size()), 0);
  check(other != INVALID_SOCKET && TestRead(other, 2).find(" 200 ") != std::string::npos,
        "slow relay connection does not block public mod manifest");
  socket_t admin = TestConnect(port);
  const std::string ban = "GET /api/ban?key=local-test-token&ip=127.0.0.1 HTTP/1.1\r\nHost: localhost\r\n\r\n";
  if (admin != INVALID_SOCKET) send(admin, ban.data(), static_cast<int>(ban.size()), 0);
  check(admin != INVALID_SOCKET && TestRead(admin, 2).find(" 200 ") != std::string::npos,
        "dashboard accepts the admin command");
  if (admin != INVALID_SOCKET) LARECOMP_CLOSESOCK(admin);
  std::vector<AdminCmd> commands;
  { std::lock_guard<std::mutex> lock(g_mtx); commands.swap(g_cmds); }
  std::unordered_map<uint64_t, Peer> peers;
  peers[1].addr.sin_addr.s_addr = htonl(0x7f000001);
  std::unordered_set<uint32_t> banned;
  std::unordered_map<uint32_t, int64_t> kicked;
  for (const auto& command : commands)
    ApplyAdminCommand(command, 0, peers, banned, kicked, [&](uint64_t sid, const char*) { peers.erase(sid); });
  check(commands.size() == 1 && peers.empty() && banned.count(htonl(0x7f000001)),
        "admin command removes and bans the player");
  const std::string log = capture.Finish();
  check(log.find("admin dashboard:") != std::string::npos && log.find(g_token) == std::string::npos,
        "relay dashboard log never prints the admin key");
  check(log.find("admin BAN 127.0.0.x") != std::string::npos &&
            log.find("admin BAN 127.0.0.1") == std::string::npos,
        "relay admin action log masks the player address");
  fs::remove(log_path);
  if (other != INVALID_SOCKET) LARECOMP_CLOSESOCK(other);
  if (slow != INVALID_SOCKET) LARECOMP_CLOSESOCK(slow);
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  socket_t cap_probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in cap_addr{}; cap_addr.sin_family = AF_INET; cap_addr.sin_addr.s_addr = htonl(0x7f000001);
  if (cap_probe == INVALID_SOCKET || bind(cap_probe, reinterpret_cast<sockaddr*>(&cap_addr), sizeof(cap_addr)) != 0)
    std::_Exit(1);
  socklen_t cap_len = sizeof(cap_addr);
  if (getsockname(cap_probe, reinterpret_cast<sockaddr*>(&cap_addr), &cap_len) != 0) std::_Exit(1);
  const uint16_t cap_port = ntohs(cap_addr.sin_port);
  LARECOMP_CLOSESOCK(cap_probe);
  std::thread(HttpServer, cap_port, htonl(0x7f000001), 4).detach();
  std::vector<socket_t> open;
  for (int i = 0; i < 4; ++i) {
    socket_t s = INVALID_SOCKET;
    for (int attempt = 0; attempt < 100 && s == INVALID_SOCKET; ++attempt) {
      s = TestConnect(cap_port);
      if (s == INVALID_SOCKET) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (s != INVALID_SOCKET) { send(s, "GET / HTTP/1.1\r\n", 16, 0); open.push_back(s); }
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  socket_t fifth = TestConnect(cap_port);
  if (fifth != INVALID_SOCKET) send(fifth, request.data(), static_cast<int>(request.size()), 0);
  const std::string cap_reply = fifth != INVALID_SOCKET ? TestRead(fifth, 2) : std::string();
  check(open.size() == 4 && fifth != INVALID_SOCKET && cap_reply.find(" 503 ") != std::string::npos,
        "relay configured per-IP cap rejects a fifth connection with HTTP 503");
  if (fifth != INVALID_SOCKET) LARECOMP_CLOSESOCK(fifth);
  for (socket_t s : open) LARECOMP_CLOSESOCK(s);

  bool released = false;
  const auto release_deadline = http::Clock::now() + std::chrono::seconds(5);
  while (!released && http::Clock::now() < release_deadline) {
    socket_t s = TestConnectUntil(cap_port, release_deadline);
    if (s != INVALID_SOCKET) {
      send(s, request.data(), static_cast<int>(request.size()), 0);
      released = TestReadUntil(s, (std::min)(release_deadline, http::Clock::now() + std::chrono::seconds(1))).find(" 200 ") != std::string::npos;
      LARECOMP_CLOSESOCK(s);
    }
    if (!released) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  check(released, "relay releases per-IP slots after close");

  const fs::path dir = fs::temp_directory_path() /
      ("larecomp_relay_download_" + std::to_string(http::Clock::now().time_since_epoch().count()));
  fs::create_directories(dir);
  const fs::path file = dir / "payload.bin";
  const std::string block(65536, 'x');
  {
    std::ofstream out(file, std::ios::binary);
    for (int i = 0; i < 256; ++i) out.write(block.data(), block.size());
  }
  {
    auto state = std::make_shared<ModsState>();
    state->manifest = "test manifest\n";
    state->files["test/payload.bin"] = {file, 256ull * block.size()};
    std::lock_guard<std::mutex> lock(g_mods_mtx);
    g_mods = state;
  }
  const bool loopback2 = SecondLoopbackAvailable();
  if (loopback2) {
    std::vector<socket_t> downloads;
    const std::string get_file = "GET /mods/file/test/payload.bin HTTP/1.1\r\nHost: localhost\r\n\r\n";
    for (int i = 0; i < 8; ++i) {
      socket_t s = TestConnect(port, 0x7f000002 + static_cast<uint32_t>(i / 3));
      int buffer_size = 4096;
      if (s != INVALID_SOCKET) {
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buffer_size), sizeof(buffer_size));
        send(s, get_file.data(), static_cast<int>(get_file.size()), 0);
        downloads.push_back(s);
      }
      for (int j = 0; j < 100 && g_downloads.load() < i + 1; ++j)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    socket_t manifest = TestConnect(port);
    if (manifest != INVALID_SOCKET) send(manifest, request.data(), static_cast<int>(request.size()), 0);
    check(downloads.size() == 8 && g_downloads.load() >= 8 && manifest != INVALID_SOCKET &&
              TestRead(manifest, 3).find(" 200 ") != std::string::npos,
          "eight held downloads do not block the manifest");
    if (manifest != INVALID_SOCKET) LARECOMP_CLOSESOCK(manifest);
    socket_t excess_download = TestConnect(port, 0x7f000002);
    if (excess_download != INVALID_SOCKET)
      send(excess_download, get_file.data(), static_cast<int>(get_file.size()), 0);
    check(excess_download != INVALID_SOCKET && TestRead(excess_download, 3).find(" 503 ") != std::string::npos,
          "one address cannot hold more than three downloads");
    if (excess_download != INVALID_SOCKET) LARECOMP_CLOSESOCK(excess_download);
    socket_t another_download = TestConnect(port, 0x7f000005);
    if (another_download != INVALID_SOCKET)
      send(another_download, get_file.data(), static_cast<int>(get_file.size()), 0);
    check(another_download != INVALID_SOCKET && TestRead(another_download, 3).find(" 200 ") != std::string::npos,
          "another address can start a download");
    if (another_download != INVALID_SOCKET) LARECOMP_CLOSESOCK(another_download);
    for (int i = 0; i < 200 && g_downloads.load() > 8; ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    std::vector<socket_t> limited_downloads;
    for (int i = 0; i < 3; ++i) {
      socket_t s = TestConnect(cap_port, 0x7f000006);
      int buffer_size = 4096;
      if (s != INVALID_SOCKET) {
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buffer_size), sizeof(buffer_size));
        send(s, get_file.data(), static_cast<int>(get_file.size()), 0);
        limited_downloads.push_back(s);
      }
      for (int j = 0; j < 100 && g_downloads.load() < 9 + i; ++j)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    socket_t held_cap = TestConnect(cap_port, 0x7f000006);
    if (held_cap != INVALID_SOCKET) send(held_cap, "GET / HTTP/1.1\r\n", 16, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    socket_t capped_manifest = TestConnect(cap_port, 0x7f000006);
    if (capped_manifest != INVALID_SOCKET)
      send(capped_manifest, request.data(), static_cast<int>(request.size()), 0);
    check(limited_downloads.size() == 3 && held_cap != INVALID_SOCKET && g_downloads.load() >= 11 && capped_manifest != INVALID_SOCKET &&
              TestRead(capped_manifest, 3).find(" 503 ") != std::string::npos,
          "active downloads continue to count against the configured per-IP cap");
    if (capped_manifest != INVALID_SOCKET) LARECOMP_CLOSESOCK(capped_manifest);
    if (held_cap != INVALID_SOCKET) LARECOMP_CLOSESOCK(held_cap);
    for (socket_t s : limited_downloads) LARECOMP_CLOSESOCK(s);
    for (socket_t s : downloads) LARECOMP_CLOSESOCK(s);
    for (int i = 0; i < 200 && g_downloads.load(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    check(g_downloads.load() == 0, "closed downloads release their slots");
  } else {
    for (const char* name : {
             "eight held downloads do not block the manifest",
             "one address cannot hold more than three downloads",
             "another address can start a download",
             "active downloads continue to count against the configured per-IP cap",
             "closed downloads release their slots"})
      SkipSecondLoopback(name);
  }

  // Match Connections::Add's TCP_NODELAY and bound both ends of each
  // transfer. Tiny writes can otherwise wait for delayed acknowledgements,
  // and an autotuned receive window can keep a stalled sender progressing.
  constexpr int window = 64 * 1024;
  auto configure_sender = [&](socket_t s) {
    return http::Nonblocking(s) && http::NoDelay(s) &&
           setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&window),
                      sizeof(window)) == 0;
  };
  const fs::path small_file = dir / "slow.bin";
  // On macOS several hundred KiB can be buffered before the writer
  // blocks. Pace bytes against a fixed clock so short reads and late
  // wakeups don't accumulate enough delay to starve the next window
  // update. At 640 KiB/s a 2 MiB body takes over three seconds.
  constexpr auto progress_idle = std::chrono::milliseconds(1500);
  constexpr int bytes_per_second = 640 * 1024;
  constexpr int blocks = 32;
  const size_t expected = blocks * block.size();
  {
    std::ofstream out(small_file, std::ios::binary);
    for (int i = 0; i < blocks; ++i) out.write(block.data(), block.size());
  }
  auto check_progress = [&](const char* name, auto send_body) {
    socket_t listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in local{}; local.sin_family = AF_INET; local.sin_addr.s_addr = htonl(0x7f000001);
    bool progress_ok = listener != INVALID_SOCKET && bind(listener, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == 0 &&
                       listen(listener, 1) == 0;
    socklen_t local_len = sizeof(local);
    progress_ok = progress_ok && getsockname(listener, reinterpret_cast<sockaddr*>(&local), &local_len) == 0;
    socket_t reader = progress_ok ? TestConnect(ntohs(local.sin_port), 0, window) : INVALID_SOCKET;
    socket_t writer = reader != INVALID_SOCKET ? accept(listener, nullptr, nullptr) : INVALID_SOCKET;
    if (listener != INVALID_SOCKET) LARECOMP_CLOSESOCK(listener);
    progress_ok = progress_ok && writer != INVALID_SOCKET && configure_sender(writer);
    const auto progress_start = http::Clock::now();
    auto send_end = progress_start;
    std::thread transfer([&] {
      if (writer != INVALID_SOCKET) {
        if (progress_ok) send_body(writer, progress_start + std::chrono::seconds(30));
        send_end = http::Clock::now();
        LARECOMP_CLOSESOCK(writer);
      }
    });
    size_t received = 0;
    std::string response_head;
    bool have_head = false;
    char data[window];
    while (reader != INVALID_SOCKET) {
      const int n = recv(reader, data, sizeof(data), 0);
      if (n <= 0) break;
      if (have_head) {
        received += static_cast<size_t>(n);
      } else {
        response_head.append(data, n);
        const size_t end = response_head.find("\r\n\r\n");
        if (end != std::string::npos) {
          received = response_head.size() - end - 4;
          have_head = true;
          response_head.clear();
        }
      }
      const auto due = std::chrono::microseconds(received * 1000000LL / bytes_per_second);
      std::this_thread::sleep_until(progress_start + due);
    }
    if (reader != INVALID_SOCKET) LARECOMP_CLOSESOCK(reader);
    transfer.join();
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(send_end - progress_start);
    if (!progress_ok || !have_head || received != expected || elapsed_ms <= progress_idle) {
      std::fprintf(stderr, "FAIL: %s "
                           "(setup %d, header %d, body %zu/%zu bytes, elapsed %lld ms)\n",
                   name, progress_ok, have_head, received, expected, static_cast<long long>(elapsed_ms.count()));
      ++failures;
    }
  };
  check_progress("slow progressing download finishes past its idle interval",
                 [&](socket_t writer, http::Deadline deadline) {
                   ServeModFile(writer, {small_file, expected}, deadline, progress_idle);
                 });
  // Each file chunk starts its own idle timer. Exercise one long send too,
  // so a missing refresh within a chunk cannot pass at a chunk boundary.
  const std::string body(expected, 'x');
  check_progress("one continuous send refreshes its idle interval",
                 [&](socket_t writer, http::Deadline deadline) {
                   if (SendHttpHead(writer, "200 OK", "application/octet-stream", expected, deadline))
                     SendWithShutdown(writer, body.data(), body.size(), deadline, progress_idle);
                 });
  {
    socket_t ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(0x7f000001);
    bool ok = ls != INVALID_SOCKET && bind(ls, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0 && listen(ls, 1) == 0;
    socklen_t n = sizeof(a);
    ok = ok && getsockname(ls, reinterpret_cast<sockaddr*>(&a), &n) == 0;
    socket_t stalled = ok ? TestConnect(ntohs(a.sin_port), 0, window) : INVALID_SOCKET;
    socket_t sender = stalled != INVALID_SOCKET ? accept(ls, nullptr, nullptr) : INVALID_SOCKET;
    if (ls != INVALID_SOCKET) LARECOMP_CLOSESOCK(ls);
    ok = ok && sender != INVALID_SOCKET && configure_sender(sender);
    const auto start = http::Clock::now();
    if (sender != INVALID_SOCKET) {
      if (ok)
        ServeModFile(sender, {file, 256ull * block.size()}, start + std::chrono::seconds(5),
                     std::chrono::milliseconds(350));
      LARECOMP_CLOSESOCK(sender);
    }
    const auto elapsed = http::Clock::now() - start;
    const bool stalled_ok = ok && stalled != INVALID_SOCKET && sender != INVALID_SOCKET &&
                            elapsed >= std::chrono::milliseconds(250) && elapsed < std::chrono::seconds(2);
    if (!stalled_ok) {
      std::fprintf(stderr, "FAIL: a stalled download ends after its idle interval (elapsed %lld ms)\n",
                   static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()));
      ++failures;
    }
    if (stalled != INVALID_SOCKET) LARECOMP_CLOSESOCK(stalled);
  }
  fs::remove_all(dir);
  std::printf("relay HTTP limits: %d failure(s)\n", failures);
  std::fflush(stdout);
  std::_Exit(failures ? 1 : 0);
}

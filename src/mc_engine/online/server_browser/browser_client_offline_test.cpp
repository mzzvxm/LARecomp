// The browser's worker must not contact either source while online is off.
// Build larecomp_browser_client_offline_test and run it; exit 0 means success.
#include "browser_client.h"
#include "settings/larecomp_settings.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using Socket = SOCKET;
constexpr Socket bad = INVALID_SOCKET;
void Close(Socket s) { closesocket(s); }
#else
#include <arpa/inet.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using Socket = int;
constexpr Socket bad = -1;
void Close(Socket s) { close(s); }
#endif

using namespace std::chrono_literals;
void Check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}
bool Readable(Socket s) {
    fd_set set; FD_ZERO(&set); FD_SET(s, &set);
    timeval tv{0, 20000};
    return select(int(s) + 1, &set, nullptr, nullptr, &tv) > 0;
}
struct Fake {
    Socket sock = bad;
    std::atomic<bool> stop{false};
    std::atomic<int> hits{0};
    std::thread worker;
    uint16_t port = 0;
    explicit Fake(bool tcp) {
        sock = socket(AF_INET, tcp ? SOCK_STREAM : SOCK_DGRAM, tcp ? IPPROTO_TCP : IPPROTO_UDP);
        Check(sock != bad, "socket");
        sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        Check(bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0, "bind");
        if (tcp) Check(listen(sock, 8) == 0, "listen");
#ifndef _WIN32
        socklen_t n = sizeof(addr);
        Check(getsockname(sock, reinterpret_cast<sockaddr*>(&addr), &n) == 0, "getsockname");
#else
        int len = sizeof(addr);
        Check(getsockname(sock, reinterpret_cast<sockaddr*>(&addr), &len) == 0, "getsockname");
#endif
        port = ntohs(addr.sin_port);
        worker = std::thread([this, tcp] {
            while (!stop) {
                if (!Readable(sock)) continue;
                if (tcp) {
                    Socket c = accept(sock, nullptr, nullptr);
                    if (c == bad) continue;
                    ++hits;
                    if (Readable(c)) { char b[2048]; recv(c, b, sizeof(b), 0); }
                    const char reply[] = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                    send(c, reply, int(sizeof(reply) - 1), 0); Close(c);
                } else {
                    char b[2048];
                    if (recv(sock, b, sizeof(b), 0) > 0) ++hits;
                }
            }
        });
    }
    ~Fake() { stop = true; worker.join(); Close(sock); }
    std::string Address() const { return "127.0.0.1:" + std::to_string(port); }
};

int main() {
#ifdef _WIN32
    WSADATA data{}; Check(WSAStartup(MAKEWORD(2,2), &data) == 0, "WSAStartup");
#endif
    Fake master(true), relay(false);
    using larecomp::cvar::SetFlagByName;
    SetFlagByName("online_master_server", master.Address());
    SetFlagByName("server_browser_servers", relay.Address());
    SetFlagByName("mcla_online_server", "");
    SetFlagByName("mcla_online_enable", "false");
    {
        larecomp::browser::Client client;
        client.Refresh(); client.SetAutoRefresh(true);
        std::this_thread::sleep_for(9000ms); // includes the automatic refresh interval
        Check(master.hits == 0 && relay.hits == 0, "offline startup, refresh and auto refresh contacted a server");
#ifdef _WIN32
        SetFlagByName("mcla_online_enable", "true");
        client.SetAutoRefresh(false); client.Refresh();
        const auto end = std::chrono::steady_clock::now() + 8s;
        while ((master.hits == 0 || relay.hits == 0 || client.Take().refreshing) && std::chrono::steady_clock::now() < end)
            std::this_thread::sleep_for(20ms);
        Check(master.hits > 0 && relay.hits > 0, "online refresh did not contact both fakes");
#endif
    }
    std::puts("PASS browser offline and online");
}

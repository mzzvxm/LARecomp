// Which server Rate My Ride, the leaderboards and the tournament come from when the player's own has none
// (rate_my_ride/rmr_fallback.h), and what the online tool keeps of the answer (online_tool/rmr_choice_file.h).
// Loopback only.
#include "../online_tool/rmr_choice_file.h"
#include "../rate_my_ride/rmr_fallback.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_t = SOCKET;
#define CLOSE_SOCKET closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
#define CLOSE_SOCKET close
#endif

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <string>
#include <thread>

using namespace rmr::client;
using namespace std::chrono_literals;

namespace {

void Check(bool ok, const char* why) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", why);
        std::exit(1);
    }
}

Target Server(const std::string& host, uint16_t port) {
    Target t;
    t.remote = true;
    t.host = host;
    t.port = port;
    return t;
}

// One HTTP server on 127.0.0.1 that answers every request with `reply`; an empty reply means it keeps the
// connection open and says nothing.
struct Fake {
    socket_t listener;
    uint16_t port = 0;
    std::atomic<int> requests{0};
    std::thread worker;
    explicit Fake(std::string reply) {
        listener = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        Check(bind(listener, reinterpret_cast<sockaddr*>(&at), sizeof(at)) == 0 && listen(listener, 8) == 0, "fake server");
        socklen_t size = sizeof(at);
        getsockname(listener, reinterpret_cast<sockaddr*>(&at), &size);
        port = ntohs(at.sin_port);
        worker = std::thread([this, reply] {
            for (;;) {
                const socket_t peer = accept(listener, nullptr, nullptr);
                if (peer == socket_t(-1)) return;
                ++requests;
                char buffer[4096];
                recv(peer, buffer, sizeof(buffer), 0);
                if (reply.empty()) std::this_thread::sleep_for(800ms);
                else {
                    send(peer, reply.data(), int(reply.size()), 0);
                    shutdown(peer, 1);  // send side; then read what is left, so that closing does not reset
                    while (recv(peer, buffer, sizeof(buffer), 0) > 0) {}
                }
                CLOSE_SOCKET(peer);
            }
        });
    }
    ~Fake() {
#ifndef _WIN32
        shutdown(listener, SHUT_RDWR);
#endif
        CLOSE_SOCKET(listener);
        worker.join();
    }
};

std::string Http(int status, const std::string& body) {
    return "HTTP/1.1 " + std::to_string(status) + " x\r\nContent-Length: " + std::to_string(body.size()) +
           "\r\nConnection: close\r\n\r\n" + body;
}

std::string RmrReply() {
    rmr::Response response;
    const std::vector<uint8_t> bytes = rmr::EncodeResponse(response);
    return Http(200, std::string(bytes.begin(), bytes.end()));
}

void Rule() {
    Check(AsksFirst("", Server("friend", 31002)), "a friend's server is asked");
    Check(!AsksFirst("friend:31002", Server("friend", 31002)), "rmr_server set: that server only");
    Check(!AsksFirst("play.test", Server("play.test", 31002)), "rmr_server names the official one");
    Check(!AsksFirst("", Server("play.test", 31002)), "official by name");
    Check(!AsksFirst("", Server("PLAY.test", 31002)), "official by name, any case");
    Check(!AsksFirst("", Server("127.0.0.9", 31002)), "official by number");
    Check(!AsksFirst("", Target{}), "offline or rmr_server local");
}

void Pair() {
    using larecomp::server_alias::IsLoopbackNumber;
    Check(IsLoopbackNumber("127.0.0.1") && IsLoopbackNumber("127.0.0.9") && IsLoopbackNumber("127.255.255.255"), "loopback");
    for (const char* bad : {"127.evil.example", "127.0.0.1.evil", "127.0.0", "127.0.0.256", "127.0.0.1 ", "128.0.0.1",
                            "10.0.0.1", "127..0.1", "127.0.0.1.", "127.0000.0.1", ""})
        Check(!IsLoopbackNumber(bad), bad);
}

void Probe() {
    Fake ours(RmrReply()), busy(Http(429, "")), full(Http(503, "")), other(Http(200, "<html>hello</html>")),
        missing(Http(404, "")), silent("");
    Check(AnswersAt(Server("127.0.0.1", ours.port), 1000, 1000, 1), "our server answers");
    Check(AnswersAt(Server("127.0.0.1", busy.port), 1000, 1000, 1), "429 is a server");
    Check(AnswersAt(Server("127.0.0.1", full.port), 1000, 1000, 1), "503 is a server");
    Check(!AnswersAt(Server("127.0.0.1", other.port), 1000, 1000, 2) && other.requests == 1, "something else answers");
    Check(!AnswersAt(Server("127.0.0.1", missing.port), 1000, 1000, 1), "404");
    Check(!AnswersAt(Server("127.0.0.1", silent.port), 1000, 200, 2) && silent.requests >= 1, "hangs");
    uint16_t closed;
    {
        Fake gone(RmrReply());
        closed = gone.port;
    }
    Check(!AnswersAt(Server("127.0.0.1", closed), 300, 300, 1), "refused");
}

void Choosing() {
    std::atomic<int> asks{0};
    std::atomic<bool> theirs{false};
    std::promise<void> gate;
    std::shared_future<void> open = gate.get_future().share();
    std::string told;
    Chooser chooser(
        [&](const Target& own) {
            ++asks;
            if (own.host == "slow") open.wait();
            return own.host == "with" || (own.host == "slow" && theirs);
        },
        [&](const Target&, const Target& used) { told = used.host; });
    const auto t0 = std::chrono::steady_clock::now();

    auto with = chooser.For("", Server("with", 31002), t0);
    Check(with && with->Wait().host == "with", "a server with Rate My Ride is used");
    Check(chooser.For("", Server("with", 31002), t0 + 24h) == with && asks == 1, "kept while the player stays");

    auto without = chooser.For("", Server("without", 31002), t0);
    const Target used = without->Wait();
    Check(used.host == "play.test" && used.port == rmr::kDefaultPort, "a server without: the official one");
    Check(chooser.For("", Server("without", 31002), t0 + 24h) == without, "kept once something was sent");

    Check(chooser.For("", Server("127.0.0.9", 31002), t0) == nullptr, "nothing to ask on the official server");
    auto again = chooser.For("", Server("without", 31002), t0);
    Check(again != without, "a new choice after a change of server");
    Check(again->Wait().host == "play.test" && asks == 3, "asked again after a change");

    auto unused = chooser.For("", Server("other", 31002), t0);
    Target seen;
    while (!unused->Peek(seen)) std::this_thread::sleep_for(1ms);
    Check(chooser.For("", Server("other", 31002), t0 + 9min) == unused, "not asked again at once");
    Check(chooser.For("", Server("other", 31002), t0 + 11min) != unused, "asked again when nothing was sent");

    auto slow = chooser.For("", Server("slow", 31002), t0);
    Destination d{Server("slow", 31002), slow};
    Check(!d.Peek(seen) && seen.host == "slow", "no answer yet, and nobody waits");
    Check(DescribeRemote(d) == "server slow:31002 (asking whether it has Rate My Ride)", "described while asking");
    auto waiting = std::async(std::launch::async, [slow] { return slow->Wait(10s); });
    std::this_thread::sleep_for(50ms);
    theirs = true;
    gate.set_value();
    Check(waiting.get().host == "slow", "a request waits for the answer");

    std::promise<void> never;
    std::shared_future<void> hold = never.get_future().share();
    Chooser stuck([hold](const Target&) {
        hold.wait();
        return true;
    });
    auto late = stuck.For("", Server("friend", 31002), t0);
    Check(late->Wait(50ms).host == "play.test", "no answer within the limit: the official one");
    never.set_value();
    std::this_thread::sleep_for(50ms);
    Check(late->Wait(50ms).host == "play.test", "and a late answer does not move it");
    Check(DescribeRemote({Server("friend", 31002), late}) == "server play.test:31002 (friend has no Rate My Ride)",
          "described as the official one");
}

void File() {
    using namespace larecomp::online_tool;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "larecomp_rmr_choice_test";
    std::filesystem::remove_all(dir);
    const std::filesystem::path file = dir / "online_tool_rmr.txt";
    const int64_t now = 1000000;
    Check(!Recall(file, "a:1", now), "no file");
    Remember(file, "a:1", true, now, now);
    Remember(file, "b:1", false, now, now);
    Check(Recall(file, "a:1", now + kKeepTheirsSeconds - 1) == std::optional<bool>(true), "theirs for a day");
    Check(!Recall(file, "a:1", now + kKeepTheirsSeconds), "then asked again");
    Check(Recall(file, "b:1", now + kKeepOfficialSeconds - 1) == std::optional<bool>(false), "official for ten minutes");
    Check(!Recall(file, "b:1", now + kKeepOfficialSeconds), "then asked again");
    Check(!Recall(file, "a:2", now) && !Recall(file, "a:1", now - 1), "another port, a clock set back");
    Check(!Remember(file, "a:1", false, now + 5, now + 5), "a later question replaces it");
    Check(Recall(file, "a:1", now + 6) == std::optional<bool>(false) && ReadChoices(file).size() == 2, "replaced");
    std::ofstream(file, std::ios::binary) << "\x01\x02 rubbish\na:1 maybe 5\n";
    Check(!Recall(file, "a:1", now), "a broken file means asking");
    Remember(file, "a:1", true, now, now);
    Check(Recall(file, "a:1", now) == std::optional<bool>(true), "and is written over");

    // A slow call asked at now - 8, another one got through and wrote at now.
    Check(Remember(file, "a:1", false, now - 8, now + 1), "a slow call does not overwrite a fresher theirs");
    Check(Recall(file, "a:1", now + 1) == std::optional<bool>(true), "which stands");

    Check(!ListedFrom(file, "a:1"), "nothing listed yet");
    RememberList(file, "a:1", false, now);
    RememberList(file, "b:1", true, now);
    Check(ListedFrom(file, "a:1") == std::optional<bool>(false) && ListedFrom(file, "b:1") == std::optional<bool>(true), "listed from");
    Check(Recall(file, "a:1", now) == std::optional<bool>(true), "the list's note is not the question's answer");
    Remember(file, "c:1", true, now + 100 * kKeepTheirsSeconds, now + 100 * kKeepTheirsSeconds);
    Check(ListedFrom(file, "a:1") == std::optional<bool>(false), "the note does not expire");
    for (int i = 0; i < 40; ++i) Remember(file, "s" + std::to_string(i) + ":1", true, now, now);
    Check(ListedFrom(file, "a:1") && ReadChoices(file).size() == kKeptServers + 2, "other servers' answers do not push it out");
    std::filesystem::remove(file);
    Check(!Recall({}, "a:1", now), "no place to keep it");
    Remember({}, "a:1", true, now, now);
    std::filesystem::remove_all(dir);
}

}  // namespace

int main() {
#ifdef _WIN32
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
#endif
    larecomp::server_alias::SetPairForTests("play.test", "127.0.0.9");
    Rule();
    Pair();
    Probe();
    Choosing();
    File();
    std::puts("PASS Rate My Ride fallback");
}

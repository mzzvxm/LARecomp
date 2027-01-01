// The mod download (mod_download.cpp) against a server on 127.0.0.1 that
// resets, closes, stalls, cuts files in half and goes away (exit 0 = passed):
//   cmake --build <build dir> --target larecomp_mod_download_test, then run
//   <build dir>/larecomp_mod_download_test.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include "mc_engine/modloader/modsbrowser/mod_download.h"
#include "mc_engine/modloader/modsbrowser/mod_download_pool.h"
#include "mc_engine/online/protocol/browser_protocol.h"
#include "mc_engine/online/http_connections.h"
#include "larecomp_log.h"

#ifndef _WIN32
#include <arpa/inet.h>
#endif

namespace fs = std::filesystem;
namespace br = larecomp::browser;
namespace http = larecomp::online::http;
using std::chrono::milliseconds;
using Clock = std::chrono::steady_clock;

namespace {

int g_failed = 0;
int g_checked = 0;

void Check(bool ok, const char* what, const std::string& detail = {}) {
    ++g_checked;
    if (ok) return;
    ++g_failed;
    std::printf("FAIL %s: [%s]\n", what, detail.c_str());
}

enum class Act { kServe, kReset, kClose, kHalf, kStall, kSilent };

std::string Content(size_t index) {
    const size_t sizes[] = {0, 1, 700, 40000, 300000};
    std::string out(sizes[index % 5] + index, '\0');
    for (size_t i = 0; i < out.size(); ++i) out[i] = char((i * 31 + index * 7) & 0xFF);
    return out;
}

// One mod, "Pack", of files "f/<n>.bin". `act` chooses what happens to the nth
// request for a file (from 1).
class Server {
public:
    std::function<Act(int n, const std::string& name)> act = [](int, const std::string&) { return Act::kServe; };

    // The same for the nth request for the list of mods.
    std::function<Act(int n)> list_act = [](int) { return Act::kServe; };
    // With it, "Pack" and a second mod each have a mod.toml.
    bool toml = false;
    // Every file is sent with its first byte changed.
    std::atomic<bool> wrong{false};

    explicit Server(size_t files) {
        for (size_t i = 0; i < files; ++i) files_["f/" + std::to_string(i) + ".bin"] = Content(i);
        Listen();
        thread_ = std::thread([this] { Accept(); });
    }
    ~Server() {
        stopping_ = true;
        thread_.join();
        for (auto& worker : workers_) worker.join();
    }
    uint16_t Port() const { return port_; }
    const std::map<std::string, std::string>& Files() const { return files_; }
    void Offer(bool mod) { offered_ = mod; }
    // Nothing listens for this long, so connects are refused.
    void Away(milliseconds time) { away_ms_ = int(time.count()); }
    int Asked(const std::string& name) {
        std::lock_guard<std::mutex> lock(mutex_);
        return asked_[name];
    }
    int Requests() const { return requests_; }
    int Lists() const { return lists_; }

private:
    void Listen() {
        listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
#ifndef _WIN32
        int yes = 1;
        setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
#endif
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(0x7f000001);
        address.sin_port = htons(port_);
        socklen_t size = sizeof(address);
        if (bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
            listen(listener_, 128) != 0 ||
            getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &size) != 0) {
            std::printf("the test server cannot listen\n");
            std::_Exit(2);
        }
        port_ = ntohs(address.sin_port);
    }
    void Accept() {
        while (!stopping_) {
            if (const int away = away_ms_.exchange(0)) {
                http::Close(listener_);
                for (int waited = 0; waited < away && !stopping_; waited += 20) std::this_thread::sleep_for(milliseconds(20));
                Listen();
            }
            if (!http::Ready(listener_, false, Clock::now() + milliseconds(20))) continue;
            const auto client = accept(listener_, nullptr, nullptr);
            workers_.emplace_back([this, client] { Serve(client); });
        }
        http::Close(listener_);
    }
    void Serve(http::Socket client) {
        std::string request;
        char buf[1024];
        while (request.find("\r\n\r\n") == std::string::npos) {
            const int n = http::Receive(client, buf, sizeof(buf), Clock::now() + std::chrono::seconds(2));
            if (n <= 0) break;
            request.append(buf, size_t(n));
        }
        const size_t a = request.find(' '), b = request.find(' ', a + 1);
        const std::string path = b == std::string::npos ? std::string() : request.substr(a + 1, b - a - 1);
        const std::string prefix = std::string(br::kModFilePrefix) + "Pack/";
        const std::string title = "title = \"A title\"\n";
        std::string body;
        Act what = Act::kServe;
        if (path == br::kModManifestPath) {
            what = list_act(++lists_);
            if (offered_) {
                body = "mod\tPack\t1\t0\t0\n";
                for (const auto& [name, content] : files_) {
                    br::Fnv1a64 hash;
                    hash.Add(content.data(), content.size());
                    char line[160];
                    std::snprintf(line, sizeof(line), "file\tPack\t%s\t%zu\t%llx\n", name.c_str(), content.size(),
                                  static_cast<unsigned long long>(hash.h));
                    body += line;
                }
                if (toml) {
                    br::Fnv1a64 hash;
                    hash.Add(title.data(), title.size());
                    for (const char* mod : {"Pack", "Second"}) {
                        char line[160];
                        if (std::string(mod) == "Second") body += "mod\tSecond\t1\t0\t0\n";
                        std::snprintf(line, sizeof(line), "file\t%s\tmod.toml\t%zu\t%llx\n", mod, title.size(),
                                      static_cast<unsigned long long>(hash.h));
                        body += line;
                    }
                }
            } else {
                body = "mod\tOther\t1\t0\t0\n";
            }
        } else if (path.starts_with(prefix)) {
            const std::string name = path.substr(prefix.size());
            {
                std::lock_guard<std::mutex> lock(mutex_);
                ++asked_[name];
            }
            what = act(++requests_, name);
            body = name == "mod.toml" ? title : files_[name];
            if (wrong && !body.empty()) body[0] ^= 1;
        } else if (path.starts_with(br::kModFilePrefix)) {
            std::lock_guard<std::mutex> lock(mutex_);
            ++asked_[path.substr(std::string(br::kModFilePrefix).size())];
            what = act(++requests_, "second");
            body = title;
        }
        if (what == Act::kSilent) {
            for (int waited = 0; waited < 20000 && !stopping_; waited += 20) {
                if (http::Ready(client, false, Clock::now() + milliseconds(20))) break;
            }
        } else if (what == Act::kReset) {
            linger now{1, 0};
            setsockopt(client, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&now), sizeof(now));
        } else if (what != Act::kClose && b != std::string::npos) {
            const std::string head =
                "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n";
            const std::string sent = head + (what == Act::kServe ? body : body.substr(0, body.size() / 2));
            http::Send(client, sent.data(), sent.size(), Clock::now() + std::chrono::seconds(2));
            // Silent with the connection open until the other end gives up.
            if (what == Act::kStall) {
                for (int waited = 0; waited < 3000 && !stopping_; waited += 20) {
                    if (http::Ready(client, false, Clock::now() + milliseconds(20))) break;
                }
            }
        }
        http::Close(client);
    }

    std::map<std::string, std::string> files_;
    std::map<std::string, int> asked_;
    std::mutex mutex_;
    std::atomic<bool> stopping_{false}, offered_{true};
    std::atomic<int> away_ms_{0}, requests_{0}, lists_{0};
    http::Socket listener_{};
    uint16_t port_ = 0;
    std::vector<std::thread> workers_;
    std::thread thread_;
};

// Short limits, so that a case takes seconds.
template <class Wait = br::download::FetchWait>
Wait Quick() {
    Wait wait;
    wait.first_pause = milliseconds(1);
    wait.longest_pause = milliseconds(20);
    if constexpr (requires { wait.lost_limit; }) {
        wait.lost_limit = milliseconds(3000);
        wait.longest_lost_pause = milliseconds(100);
        wait.idle_timeout = milliseconds(400);
        wait.list_limit = milliseconds(2500);
        wait.list_try = milliseconds(600);
    }
    return wait;
}

struct Run {
    br::ModCheck check;
    std::unique_ptr<br::ModDownload> download;
    br::ModDownload::Progress end;
    bool overran = false;  // done went past total

    template <class Download = br::ModDownload>
    static std::unique_ptr<Download> Make(uint16_t port, std::vector<br::ServerMod> mods, const fs::path& models) {
        if constexpr (std::is_constructible_v<Download, std::string, uint16_t, std::vector<br::ServerMod>, fs::path,
                                              br::download::FetchWait>)
            return std::make_unique<Download>("127.0.0.1", port, std::move(mods), models, Quick());
        else
            return std::make_unique<Download>("127.0.0.1", port, std::move(mods), models);
    }
    void Start(const Server& server, const fs::path& models) {
        check = br::CheckServerMods("127.0.0.1", server.Port(), false, false, models);
        download = Make(server.Port(), check.mods, models);
    }
    // Waits for the end, `limit` at most.
    bool Finish(milliseconds limit = std::chrono::seconds(40)) {
        const auto start = Clock::now();
        for (;;) {
            end = download->Get();
            overran = overran || end.done > end.total;
            if (end.finished) return true;
            if (Clock::now() - start > limit) return false;
            std::this_thread::sleep_for(milliseconds(1));
        }
    }
    // A download that is given up, waited out so the next case has the folder.
    void Abandon() {
        download->Cancel();
        Finish();
    }
};

bool Installed(const Server& server, const fs::path& models) {
    for (const auto& [name, content] : server.Files()) {
        std::ifstream file(models / "Pack" / fs::path(name), std::ios::binary);
        const std::string got((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        if (!file.good() && !file.eof()) return false;
        if (!fs::exists(models / "Pack" / fs::path(name)) || got != content) return false;
    }
    return true;
}

size_t Leftovers(const fs::path& models) {
    size_t count = 0;
    std::error_code error;
    for (const auto& entry : fs::directory_iterator(models, error)) {
        const auto name = entry.path().filename().string();
        count += name.starts_with(".kept_") || name.starts_with(".download_");
    }
    return count;
}

size_t LogLines(const char* about) {
    std::lock_guard<std::mutex> lock(idstub::LogMutex());
    return size_t(std::count_if(idstub::LogLines().begin(), idstub::LogLines().end(),
                                [&](const std::string& line) { return line.find(about) != std::string::npos; }));
}

void Flaky(const fs::path& models) {
    Server server(60);
    server.act = [&](int n, const std::string&) {
        if (n == 30) server.Away(milliseconds(600));
        if (n % 13 == 0) return Act::kStall;
        if (n % 7 == 0) return Act::kHalf;
        if (n % 5 == 0) return Act::kReset;
        if (n % 11 == 0) return Act::kClose;
        return Act::kServe;
    };
    const size_t before = LogLines("trying again");
    Run run;
    run.Start(server, models);
    Check(run.Finish() && !run.end.failed, "a line that keeps failing gets the whole set", run.end.error);
    Check(Installed(server, models), "every file as the server has it");
    Check(!run.overran && run.end.done == run.end.total, "the progress never passes the total",
          std::to_string(run.end.done) + "/" + std::to_string(run.end.total));
    const size_t lines = LogLines("trying again") - before;
    Check(lines == 1, "one log line for the burst", std::to_string(lines));
    Check(Leftovers(models) == 0, "nothing is left beside the mod");
}

void Cancel(const fs::path& models, Act act, const char* what) {
    Server server(4);
    server.act = [&](int, const std::string&) { return act; };
    if (act == Act::kReset) server.act = [&](int, const std::string&) {
        server.Away(std::chrono::seconds(20));
        return Act::kReset;
    };
    Run run;
    run.Start(server, models);
    std::this_thread::sleep_for(milliseconds(250));
    Check(!run.download->Get().finished, "still trying when cancelled", what);
    const auto start = Clock::now();
    run.download->Cancel();
    Check(run.Finish() && Clock::now() - start < std::chrono::seconds(1), "a cancel ends it within a second", what);
    Check(run.end.error == "cancelled", "and says so", run.end.error);
}

void GivesUp(const fs::path& models, bool away, const char* error) {
    Server server(6);
    server.act = [&](int, const std::string& name) {
        if (!away) return name == "f/4.bin" ? Act::kHalf : Act::kServe;
        server.Away(std::chrono::seconds(30));
        return Act::kReset;
    };
    Run run;
    const auto start = Clock::now();
    run.Start(server, models);
    const bool ended = run.Finish(std::chrono::seconds(20));
    const auto took = Clock::now() - start;
    Check(ended && run.end.failed && run.end.error.find(error) != std::string::npos,
          "a connection that stays broken ends with the error", run.end.error);
    Check(took >= milliseconds(2900), "and not before the limit",
          std::to_string(std::chrono::duration_cast<milliseconds>(took).count()) + " ms");
    Check(!run.overran, "the progress never passes the total", "gives up");
    if (!ended) run.Abandon();
}

// The next download, as after the game was closed, fetches only what is missing.
void CarriesOn(const fs::path& models) {
    Server server(12);
    std::atomic<bool> broken{true};
    server.act = [&](int, const std::string& name) {
        return broken && name == "f/9.bin" ? Act::kHalf : Act::kServe;
    };
    {
        Run run;
        run.Start(server, models);
        Check(run.Finish() && run.end.failed, "the first try fails");
    }
    std::vector<std::string> fetched;
    for (const auto& [name, content] : server.Files())
        if (name != "f/9.bin" && server.Asked(name) == 1) fetched.push_back(name);
    Check(fetched.size() >= 8, "most files arrived", std::to_string(fetched.size()));

    // A kept file that was damaged since, of the same size.
    const std::string damaged = "f/3.bin";
    bool touched = false;
    for (const auto& entry : fs::directory_iterator(models)) {
        const fs::path file = entry.path() / "files" / fs::path(damaged);
        if (!fs::exists(file)) continue;
        std::fstream(file, std::ios::binary | std::ios::in | std::ios::out).put('!');
        touched = true;
    }
    Check(touched, "the fetched files are kept");

    broken = false;
    Run run;
    run.Start(server, models);
    Check(run.Finish() && !run.end.failed, "the next try succeeds", run.end.error);
    Check(Installed(server, models), "with every file right, the damaged one too");
    Check(!run.overran && run.end.done == run.end.total, "kept files count once", std::to_string(run.end.done));
    bool once = true;
    for (const auto& name : fetched) once = once && server.Asked(name) == (name == damaged ? 2 : 1);
    Check(once, "kept files are not fetched again, the damaged one is");
    Check(Leftovers(models) == 0, "nothing is left once the mod is in");
}

// A staging folder of a game that was closed in the middle of a download.
void ClosedGame(const fs::path& models) {
    Server server(5);
    const fs::path left = models / ".download_Pack_1_0" / "files" / "f";
    fs::create_directories(left);
    std::ofstream(left / "4.bin", std::ios::binary) << server.Files().at("f/4.bin");
    std::ofstream(left / "3.bin", std::ios::binary) << "half";
    Run run;
    run.Start(server, models);
    Check(run.Finish() && !run.end.failed && Installed(server, models), "a download after a closed game", run.end.error);
    Check(server.Asked("f/4.bin") == 0 && server.Asked("f/3.bin") == 1, "takes the complete file and not the half one",
          std::to_string(server.Asked("f/4.bin")));
}

void Bounded(const fs::path& models) {
    Server server(6);
    server.act = [](int, const std::string& name) { return name == "f/5.bin" ? Act::kHalf : Act::kServe; };
    Run run;
    run.Start(server, models);
    Check(run.Finish() && run.end.failed && Leftovers(models) == 1, "a failed download leaves one folder");
    const fs::path other = models / ".kept_Elsewhere_1_0";
    fs::create_directories(other / "files");
    std::ofstream(other / "server") << "127.0.0.1:1";
    br::CheckServerMods("127.0.0.1", server.Port(), false, false, models);
    Check(Leftovers(models) == 2, "what the server still offers stays");
    server.Offer(false);
    br::CheckServerMods("127.0.0.1", server.Port(), false, false, models);
    Check(Leftovers(models) == 1 && fs::exists(other), "a mod the server dropped goes, another server's stays",
          std::to_string(Leftovers(models)));
}

// What the window shows while a connection is lost, and no longer after a byte.
void Shown(const fs::path& models) {
    Server server(6);
    server.act = [&](int n, const std::string&) {
        if (n == 1) {
            server.Away(milliseconds(1200));
            return Act::kReset;
        }
        return n <= 4 ? Act::kStall : Act::kServe;
    };
    Run run;
    run.Start(server, models);
    bool lost = false, back = false;
    const auto start = Clock::now();
    while (Clock::now() - start < std::chrono::seconds(20)) {
        const auto p = run.download->Get();
        if (p.finished) break;
        lost = lost || p.retrying;
        back = back || (lost && !p.retrying && p.done > 0);
        std::this_thread::sleep_for(milliseconds(1));
    }
    Check(lost, "the lost connection is shown");
    Check(back, "and no longer once bytes arrive");
    Check(run.Finish() && !run.end.failed, "the download ends", run.end.error);
}

br::ModCheck AskList(const Server& server, const fs::path& models, milliseconds& took,
                     const std::atomic<bool>* cancel = nullptr) {
    const auto start = Clock::now();
    auto check = br::CheckServerMods("127.0.0.1", server.Port(), true, false, models, cancel, Quick());
    took = std::chrono::duration_cast<milliseconds>(Clock::now() - start);
    return check;
}

void ListAsked(const fs::path& models) {
    Server server(2);
    server.toml = true;
    server.list_act = [](int n) { return n == 1 ? Act::kReset : n == 2 ? Act::kHalf : n == 3 ? Act::kSilent : Act::kServe; };
    std::atomic<int> tomls{0};
    server.act = [&](int, const std::string&) { return ++tomls <= 2 ? Act::kReset : Act::kServe; };
    milliseconds took{};
    const auto check = AskList(server, models, took);
    Check(check.ok && server.Lists() == 4, "the list is asked again", check.error + " " + std::to_string(server.Lists()));
    Check(check.mods.size() == 2 && check.mods[0].info.title == "A title" && check.mods[1].info.title == "A title",
          "and each mod.toml", std::to_string(tomls.load()));
}

void ListGone(const fs::path& models) {
    milliseconds took{};
    {
        Server server(2);
        server.list_act = [](int) { return Act::kSilent; };
        const auto check = AskList(server, models, took);
        Check(!check.ok && !check.error.empty(), "a silent server ends with the error", check.error);
        Check(server.Lists() >= 3 && took < milliseconds(2900), "after a few tries, inside the limit",
              std::to_string(server.Lists()) + " tries, " + std::to_string(took.count()) + " ms");
    }
    {
        // Gone between the list and the descriptions: one wait, not one for each mod.
        Server server(2);
        server.toml = true;
        server.act = [](int, const std::string&) { return Act::kSilent; };
        const auto check = AskList(server, models, took);
        Check(check.ok && took < milliseconds(3600) && server.Asked("Second/mod.toml") == 0,
              "a server that goes silent is not waited for once per mod", std::to_string(took.count()) + " ms");
    }
}

void ListCancelled(const fs::path& models) {
    Server server(2);
    server.list_act = [](int) { return Act::kSilent; };
    std::atomic<bool> cancel{false};
    std::thread later([&] {
        std::this_thread::sleep_for(milliseconds(200));
        cancel = true;
    });
    milliseconds took{};
    const auto check = AskList(server, models, took, &cancel);
    later.join();
    Check(!check.ok && took < milliseconds(500), "a cancel ends the asking at once", std::to_string(took.count()) + " ms");
}

// The files read into memory for the online rules.
void InMemory(const fs::path& models) {
    Server server(5);
    const auto small = [](const std::string& mod, const br::ModFile& file) { return mod == "Pack" && file.bytes < 50000; };
    std::vector<br::ServerFile> files;
    std::string error;
    const auto fetch = [&] {
        error.clear();
        return br::FetchServerFiles("127.0.0.1", server.Port(), small, files, error, nullptr, Quick());
    };
    server.act = [](int n, const std::string&) { return n == 1 ? Act::kReset : n == 2 ? Act::kHalf : Act::kServe; };
    Check(fetch(), "the files arrive", error);
    const auto whole = [&] {
        for (const auto& f : files)
            if (server.Files().at(f.file.path) != f.data) return false;
        return files.size() == 4;
    };
    Check(whole(), "as the server has them, but the large one", std::to_string(files.size()));
    const int before = server.Requests();
    Check(fetch() && whole() && server.Requests() == before, "what has not changed is not asked for again");

    // A file that is not what the list says is taken for no file.
    files.clear();
    server.wrong = true;
    Check(!fetch() && files.empty() && error.find("changed on the server") != std::string::npos, "other bytes are refused", error);
    server.wrong = false;
    Check(fetch() && whole(), "and right ones taken after", error);

    server.act = [](int, const std::string&) { return Act::kSilent; };
    const auto had = files.size();
    Check(fetch() && files.size() == had, "nothing to ask, nothing to fail");
    server.list_act = [](int) { return Act::kSilent; };
    Check(!fetch() && files.size() == had, "a server that goes away leaves what there was", error);
    server.list_act = [](int) { return Act::kServe; };
    server.Offer(false);
    Check(fetch() && files.empty(), "a mod taken off the server is gone", error);
    Check(fs::is_empty(models), "nothing is written to the disk");
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
#endif
    const std::string only = argc > 1 ? argv[1] : "";
    const fs::path root = fs::temp_directory_path() /
                          ("larecomp_mod_download_test_" + std::to_string(Clock::now().time_since_epoch().count()));
    const std::pair<const char*, std::function<void(const fs::path&)>> cases[] = {
        {"flaky", Flaky},
        {"cancel-stall", [](const fs::path& m) { Cancel(m, Act::kStall, "waiting for bytes"); }},
        {"cancel-away", [](const fs::path& m) { Cancel(m, Act::kReset, "server away"); }},
        {"gives-up-away", [](const fs::path& m) { GivesUp(m, true, "cannot connect to 127.0.0.1"); }},
        {"gives-up-half", [](const fs::path& m) { GivesUp(m, false, "connection closed early"); }},
        {"carries-on", CarriesOn},
        {"closed-game", ClosedGame},
        {"bounded", Bounded},
        {"shown", Shown},
        {"list-asked", ListAsked},
        {"list-gone", ListGone},
        {"list-cancelled", ListCancelled},
        {"in-memory", InMemory},
    };
    for (const auto& [name, run] : cases) {
        if (!only.empty() && only != name) continue;
        const auto start = Clock::now();
        const int before = g_failed;
        const fs::path models = root / name;
        fs::create_directories(models);
        run(models);
        std::printf("%s %s (%lld ms)\n", g_failed == before ? "ok  " : "FAIL", name,
                    static_cast<long long>(std::chrono::duration_cast<milliseconds>(Clock::now() - start).count()));
    }
    std::error_code error;
    fs::remove_all(root, error);
    std::printf("%d checks, %d failed\n", g_checked, g_failed);
    return g_failed ? 1 : 0;
}

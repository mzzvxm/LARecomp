// Checks mod_path_rules.h and mod_download_pool.h without the game (exit 0 = passed):
//   cmake --build <build dir> --target larecomp_mod_path_rules_test, then run
//   <build dir>/larecomp_mod_path_rules_test.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "mod_download_pool.h"
#include "mod_path_rules.h"

namespace {

int g_failed = 0;
int g_checked = 0;

void Check(bool ok, const char* what, const std::string& input) {
    ++g_checked;
    if (ok) return;
    ++g_failed;
    std::printf("FAIL %s: [%s]\n", what, input.c_str());
}

}  // namespace

// Several files at once: never more than asked, one at a time once the server
// turns a request away, a long wait while it is busy, and an end on the first
// failure or a cancel.
void FilesAtOnce() {
    using namespace larecomp::browser::download;
    using Result = FetchTry::Result;
    using std::chrono::milliseconds;
    const FetchWait quick{milliseconds(200), milliseconds(200), milliseconds(1), milliseconds(5), milliseconds(5)};
    Check(kModDownloadStreams == 2, "one of the relay's three slots is left to another player", "2");
    for (size_t count : {0u, 1u, 2u, 3u, 40u}) {
        std::atomic<bool> cancel{false};
        DownloadLine line;
        std::atomic<int> running{0}, most{0};
        std::vector<std::atomic<int>> done(count);
        const std::string error = FetchFiles(count, 3, cancel, line, [&](size_t i, const std::atomic<bool>&) -> FetchTry {
            const int now = ++running;
            for (int seen = most; now > seen && !most.compare_exchange_weak(seen, now);) {
            }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
            --running;
            ++done[i];
            return {};
        });
        bool each_once = true;
        for (auto& d : done) each_once = each_once && d == 1;
        Check(error.empty() && each_once && most <= 3, "every file once, three at most", std::to_string(count));
    }
    for (Result turned_away : {Result::kBusy, Result::kDropped}) {
        // Turned away once: the other threads end, and one asks from then on.
        std::atomic<bool> cancel{false};
        DownloadLine line;
        std::atomic<int> running{0}, most_after{0}, calls{0};
        std::atomic<bool> refused{false};
        std::vector<std::atomic<int>> done(40);
        const auto fetch = [&](size_t i, const std::atomic<bool>&) -> FetchTry {
            const bool after = calls++ > 8;
            const int now = ++running;
            if (after)
                for (int seen = most_after; now > seen && !most_after.compare_exchange_weak(seen, now);) {
                }
            std::this_thread::sleep_for(milliseconds(2));
            --running;
            if (i == 2 && !refused.exchange(true)) return {turned_away, "no room"};
            ++done[i];
            return {};
        };
        const std::string error = FetchFiles(40, 3, cancel, line, fetch, {}, quick);
        bool each_once = true;
        for (auto& d : done) each_once = each_once && d == 1;
        Check(error.empty() && each_once && line.narrowed && most_after == 1,
              "a game that is turned away gives way", std::to_string(most_after.load()));
        // The next mod of the same download starts with one.
        most_after = 0;
        calls = 100;
        FetchFiles(20, 3, cancel, line, fetch, {}, quick);
        Check(most_after == 1, "and stays at one for the next mod", std::to_string(most_after.load()));
    }
    {
        // Busy for longer than the limit while bytes still arrive: no end.
        std::atomic<bool> cancel{false};
        DownloadLine line;
        int asked = 0, told = 0;
        const auto start = std::chrono::steady_clock::now();
        const std::string error = FetchFiles(
            1, 3, cancel, line,
            [&](size_t, const std::atomic<bool>&) -> FetchTry {
                ++asked;
                ++line.received;
                if (std::chrono::steady_clock::now() - start < milliseconds(600)) return {Result::kBusy, "no room"};
                return {};
            },
            [&] { ++told; }, quick);
        Check(error.empty() && told > 1, "a busy server is waited for while the download is alive", error);
    }
    {
        std::atomic<bool> cancel{false};
        DownloadLine line;
        const std::string error = FetchFiles(
            3, 3, cancel, line, [](size_t, const std::atomic<bool>&) -> FetchTry { return {Result::kBusy, "no room"}; },
            {}, quick);
        Check(error == "no room", "a server busy with nothing arriving is given up at the limit", error);
    }
    {
        std::atomic<bool> cancel{false};
        DownloadLine line;
        std::atomic<int> asked{0};
        const auto start = std::chrono::steady_clock::now();
        const std::string error = FetchFiles(
            1, 3, cancel, line,
            [&](size_t, const std::atomic<bool>&) -> FetchTry {
                ++asked;
                return {Result::kDropped, "no answer"};
            },
            {}, quick);
        Check(error == "no answer" && asked > 5 && std::chrono::steady_clock::now() - start >= quick.lost_limit,
              "a connection that keeps closing is given up at the limit", error);
    }
    {
        std::atomic<bool> cancel{false};
        DownloadLine line;
        std::atomic<int> started{0};
        const std::string error = FetchFiles(1000, 3, cancel, line, [&](size_t i, const std::atomic<bool>&) -> FetchTry {
            ++started;
            if (i == 7) return {Result::kFailed, "file 7 is damaged"};
            std::this_thread::sleep_for(milliseconds(1));
            return {};
        });
        Check(error == "file 7 is damaged" && started < 100, "the first failure ends the download", error);
    }
    {
        std::atomic<bool> cancel{false};
        DownloadLine line;
        std::atomic<int> started{0};
        const std::string error = FetchFiles(1000, 3, cancel, line, [&](size_t i, const std::atomic<bool>&) -> FetchTry {
            ++started;
            if (i == 4) cancel = true;
            return {};
        });
        Check(error == "cancelled" && started < 20, "a cancel ends the download", error);
    }
    {
        // A cancel does not wait out the pause before the next ask.
        std::atomic<bool> cancel{false};
        DownloadLine line;
        const FetchWait slow{std::chrono::minutes(20), std::chrono::minutes(1), std::chrono::seconds(30),
                             std::chrono::seconds(30), std::chrono::seconds(30)};
        std::thread later([&] {
            std::this_thread::sleep_for(milliseconds(50));
            cancel = true;
        });
        const auto start = std::chrono::steady_clock::now();
        const std::string error = FetchFiles(
            1, 3, cancel, line, [](size_t, const std::atomic<bool>&) -> FetchTry { return {Result::kBusy, "busy"}; }, {},
            slow);
        later.join();
        Check(error == "cancelled" && std::chrono::steady_clock::now() - start < std::chrono::seconds(5),
              "a cancel ends a wait", error);
    }
}

int main() {
    using namespace larecomp::browser;

    for (const char* bad : {"a.exe.", "b.exe ", "d./file.png", "d /file.png", "CON", "con.txt",
                            "d/nul", "COM1.png", "LPT\xC2\xB9.x", "aux .txt", "x.EXE", "a:b",
                            "a\\b", "../x", "x/./y", "x//y", "x?.png", "x.png ", "/x", "x/",
                            "a.hta", "a.Url", "dir/a.ps1", "a\x01.png", ".hidden", ""})
        Check(!ValidModPath(bad), "path must be refused", bad);
    Check(!ValidModPath(std::string(401, 'a')), "path of 401 characters must be refused", "401");

    for (const char* good : {"ok/file.png", "COM10.png", "console.txt", "mod.toml",
                             "files/ui/mc4stringtable.strtbl", "a b/c d.xtd", "x.exe.txt"})
        Check(ValidModPath(good), "path must be accepted", good);
    Check(ValidModPath(std::string(400, 'a')), "path of 400 characters must be accepted", "400");

    for (const char* good : {"Mod-1.2", "a", "my_mod"})
        Check(ValidModName(good), "name must be accepted", good);
    for (const char* bad : {"mod.", "con", "Nul.pack", ".x", "a b", "a/b", "\xC3\xA9", ""})
        Check(!ValidModName(bad), "name must be refused", bad);
    Check(!ValidModName(std::string(65, 'a')), "name of 65 characters must be refused", "65");

    Check(FoldAscii("AbC") == "abc", "FoldAscii", "AbC");

    FilesAtOnce();

    std::printf("%d checks, %d failed\n", g_checked, g_failed);
    return g_failed ? 1 : 0;
}

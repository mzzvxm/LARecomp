#include "catalog_identity.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

using namespace larecomp::settings_ui;

int RunCatalogStartup(const std::string& mode) {
    const auto path = std::filesystem::current_path() /
        ("catalog-startup-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    auto lock_path = path;
    lock_path += ".lock";
    const std::string known = R"({"schema":"larecomp.settings-ui","schema_version":1,"min_reader":1,"expr_version":1,"settings":{},"tabs":[],"generated":{"game_version":"v","commit":"c","exe_id":"e"},"keyboard_bindings":{"unsupported_keys_known":true,"unsupported_keys":["A"],"reserved_keys":[],"reserved_bindings":[]}})";
    const auto write = [&](const std::string& bytes) { std::ofstream(path, std::ios::binary | std::ios::trunc) << bytes; };
    const auto read = [&] { std::ifstream f(path, std::ios::binary); return std::string(std::istreambuf_iterator<char>(f), {}); };
    write(known);
    bool pass = false;
    if (mode == "busy") {
        std::atomic<bool> held{false};
        std::thread other([&] {
            CatalogFileLock lock(path);
            held.store(lock.acquired());
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        });
        while (!held.load()) std::this_thread::yield();
        try {
            RefreshCatalogForGame(path, "v", "c", [] { return std::string("e"); },
                                  [](const CatalogIdentity&) {}, write);
            pass = read().find("\"unsupported_keys_known\":false") != std::string::npos;
        } catch (...) {}
        other.join();
    } else if (mode == "timeout") {
        std::atomic<bool> held{false}, release{false};
        std::thread other([&] {
            CatalogFileLock lock(path);
            held.store(lock.acquired());
            while (!release.load()) std::this_thread::yield();
        });
        while (!held.load()) std::this_thread::yield();
        const auto start = std::chrono::steady_clock::now();
        bool threw = false;
        try {
            RefreshCatalogForGame(path, "v", "c", [] { return std::string("e"); },
                                  [](const CatalogIdentity&) {}, write);
        } catch (const std::runtime_error&) { threw = true; }
        const auto elapsed = std::chrono::steady_clock::now() - start;
        release.store(true);
        other.join();
        pass = threw && elapsed >= std::chrono::milliseconds(1800) &&
               elapsed < std::chrono::seconds(5) && read() == known;
    } else if (mode == "refused") {
        bool threw = false;
        try {
            RefreshCatalogForGame(path, "v", "c", [] { return std::string("e"); },
                                  [](const CatalogIdentity&) {},
                                  [](const std::string&) { throw std::runtime_error("replace refused"); });
        } catch (const std::runtime_error&) { threw = true; }
        pass = threw && read() == known;
    }
    std::filesystem::remove(path);
    std::filesystem::remove(lock_path);
    std::printf("catalog startup %s: %s\n", mode.c_str(), pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}

int main(int argc, char** argv) {
    if (argc == 2) return RunCatalogStartup(argv[1]);
    if (argc != 1) return 2;
    for (const char* mode : {"busy", "timeout", "refused"})
        if (RunCatalogStartup(mode)) return 1;
    return 0;
}

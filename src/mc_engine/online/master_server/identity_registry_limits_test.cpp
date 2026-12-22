// Standalone, from this folder: clang++ -std=c++20 identity_registry_limits_test.cpp
// identity_registry.cpp ../../../../thirdparty/monocypher/monocypher.c -o identity_registry_limits_test
#include "identity_display.h"
#include "identity_key_file.h"
#include "identity_registry.h"
#include "../test_log_capture.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace id = larecomp::identity;
namespace fs = std::filesystem;

namespace larecomp::identity {
struct RegistryLimitsProbe {
    static int AddressCount(Registry& registry, const std::string& ip, int64_t now) {
        const auto it = registry.register_ip_rate_.find(ip);
        if (it == registry.register_ip_rate_.end()) return 0;
        if (now < it->second.first || now - it->second.first >= 86400) return 0;
        return it->second.second;
    }
};
}  // namespace larecomp::identity

static std::string Claim(id::Registry& registry, const id::KeyPair& key, const std::string& nick,
                         const std::string& salt, const std::string& peer = "127.0.0.1") {
    const int64_t now = id::NowUnix();
    const std::string pub = id::ToHex(key.pub, 32);
    uint8_t sig[64];
    id::Sign(sig, key, id::RequestMessage("claim", nick, pub, now, salt, ""));
    return registry.Handle("op=claim\nnick=" + nick + "\npubkey=" + pub + "\ntime=" +
                               std::to_string(now) + "\nsalt=" + salt + "\nsig=" +
                               id::ToHex(sig, sizeof(sig)) + "\n", peer);
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    int failures = 0;
    auto check = [&](bool ok, const char* name) {
        if (!ok) { std::printf("FAIL: %s\n", name); ++failures; }
    };
    {
        const id::RegistryConfig defaults;
        check(defaults.registrations_per_ip_per_day == 50 &&
                  defaults.requests_per_ip_per_minute > 30 &&
                  defaults.registrations_per_day == 20000,
              "default registration limits allow a carrier address and cap new nicks at 20000/day");
    }
    id::TicketBody body{};
    std::puts("checking ticket and display");
    std::memset(body.pubkey, 0xa5, sizeof(body.pubkey));
    id::SetTicketNick(body, std::string(500, 'X'));
    check(body.nick_len == id::kNickMax && body.nick[15] == 0 && body.pubkey[0] == 0xa5,
          "ticket name is bounded and leaves the key intact");
    check(id::CleanStoredDisplay("A\tB\nC\rD\x01\x7f" "EF") == "ABCDEF",
          "stored display strips control characters");

    const fs::path dir = fs::temp_directory_path() /
        ("larecomp_identity_limits_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    std::puts("preparing registry");
    uint8_t a[32] = {1}, b[32] = {2};
    const auto owner = id::KeyPairFromSeed(a);
    const auto visitor = id::KeyPairFromSeed(b);
    {
        std::ofstream db(dir / "identity_db.txt", std::ios::binary);
        db << "# larecomp nick registry v1\n"
           << "player\tABC\t\x01" "DEFGHIJKLMNOPQRSTUVWXYZ\t" << id::ToHex(owner.pub, 32)
           << "\t1\t" << id::NowUnix() << "\t" << id::RecoveryHash("player", "CODE")
           << "\t\t0\n";
    }
    id::Registry registry;
    std::puts("opening registry");
    id::RegistryConfig config;
    config.dir = dir.string() + "/";
    std::string error;
    check(registry.Open(config, &error), "open registry");
    std::puts("checking claims");
    check(Claim(registry, visitor, "player", "0123456789ABCDEF").find("owner_nick=ABCDEFGHIJKLMNO\n") !=
              std::string::npos, "loaded display with an embedded tab is cleaned and capped");
    check(Claim(registry, visitor, "another", "0123456789ABCDE0").find("status=ok\n") != std::string::npos,
          "registration saves the loaded registry");
    std::ifstream saved(dir / "identity_db.txt", std::ios::binary);
    const std::string contents{std::istreambuf_iterator<char>(saved), {}};
    saved.close();
    check(contents.find("player\tABCDEFGHIJKLMNO\t") != std::string::npos &&
              contents.find('\x01') == std::string::npos, "save preserves the cleaned display");
    const size_t before = registry.size();
    fs::create_directory(dir / "identity_db.txt.tmp");
    check(Claim(registry, visitor, "storagefail", "0123456789ABCDE1").find("status=ok\n") ==
              std::string::npos && registry.size() == before,
          "failed registry save does not issue a successful claim");
    fs::remove(dir / "identity_db.txt.tmp");
    check(fs::exists(dir / "identity_master.key.bak"), "signing key has a backup");
#ifndef _WIN32
    struct stat other_owner{};
    other_owner.st_mode = S_IFREG | 0600;
    other_owner.st_uid = geteuid() == 0 ? 1 : 0;
    const char* owner_problem = id::KeyFileProblem(other_owner);
    check(owner_problem && std::string(owner_problem) == "owned by another user",
          "explain a key owned by another user");
    if (geteuid() == 0) {
        std::puts("checking signing key with another owner");
        const fs::path owner_dir = dir / "other-owner";
        fs::create_directories(owner_dir);
        const fs::path other_key = owner_dir / "identity_master.key";
        fs::copy_file(dir / "identity_master.key", other_key);
        const bool changed_owner = chown(other_key.c_str(), 1, static_cast<gid_t>(-1)) == 0;
        id::RegistryConfig owner_config = config;
        owner_config.dir = owner_dir.string() + "/";
        id::Registry owner_registry;
        check(changed_owner && !owner_registry.Open(owner_config, &error) &&
                  error.find("owned by another user") != std::string::npos,
              "reject a signing key owned by another user");
    }
    struct stat primary{}, backup{};
    check(stat((dir / "identity_master.key").c_str(), &primary) == 0 &&
              stat((dir / "identity_master.key.bak").c_str(), &backup) == 0 &&
              (primary.st_mode & 0777) == 0600 && (backup.st_mode & 0777) == 0600,
          "signing key and backup are owner-only");
    const fs::path link_dir = dir / "symlink";
    fs::create_directories(link_dir);
    fs::create_symlink(link_dir / "missing", link_dir / "identity_master.key");
    id::RegistryConfig symlink_config = config;
    symlink_config.dir = link_dir.string() + "/";
    id::Registry symlink_registry;
    check(!symlink_registry.Open(symlink_config, &error) && error.find("symbolic link") != std::string::npos,
          "explain a dangling symlink signing key");
    const fs::path backup_path = dir / "identity_master.key.bak";
    const fs::path saved_backup = dir / "identity_master.key.saved";
    fs::rename(backup_path, saved_backup);
    fs::create_symlink("identity_master.key", backup_path);
    id::Registry backup_link_registry;
    check(!backup_link_registry.Open(config, &error) && error.find(backup_path.string()) != std::string::npos &&
              error.find("symbolic link") != std::string::npos,
          "explain a symlink signing-key backup");
    fs::remove(backup_path);
    fs::rename(saved_backup, backup_path);
#endif
    {
        const fs::path limited_dir = dir / "limit-ip";
        fs::create_directories(limited_dir);
        id::RegistryConfig limited = config;
        limited.dir = limited_dir.string() + "/";
        limited.registrations_per_ip_per_day = 2;
        limited.registrations_per_day = 100;
        limited.requests_per_ip_per_minute = 100;
        id::Registry limited_registry;
        check(limited_registry.Open(limited, &error), "open registry with a per-IP registration flag");
        check(Claim(limited_registry, visitor, "Alpha", "0123456789ABCDE2").find("status=ok\n") != std::string::npos,
              "first new nick registers under the per-IP limit");
        check(Claim(limited_registry, owner, "Beta", "0123456789ABCDE3").find("status=ok\n") != std::string::npos,
              "second new nick registers under the per-IP limit");
        check(Claim(limited_registry, owner, "Gamma", "0123456789ABCDE4").find("status=rate_limited\n") !=
                  std::string::npos,
              "third new nick from one IP is rate limited by the flag");
    }
    {
        const fs::path cap_dir = dir / "limit-global";
        fs::create_directories(cap_dir);
        id::RegistryConfig capped = config;
        capped.dir = cap_dir.string() + "/";
        capped.registrations_per_ip_per_day = 10;
        capped.registrations_per_day = 2;
        capped.requests_per_ip_per_minute = 100;
        id::Registry capped_registry;
        check(capped_registry.Open(capped, &error), "open registry with a global daily cap");
        std::string first, second, third, fourth;
        {
            TestLogCapture capture(dir / "global-cap.log");
            check(capture.good(), "capture global cap log");
            first = Claim(capped_registry, owner, "One", "0123456789ABCDE5", "10.0.0.1");
            second = Claim(capped_registry, visitor, "Two", "0123456789ABCDE6", "10.0.0.2");
            third = Claim(capped_registry, owner, "Three", "0123456789ABCDE7", "10.0.0.3");
            fourth = Claim(capped_registry, visitor, "Four", "0123456789ABCDE8", "10.0.0.4");
            const std::string log = capture.Finish();
            size_t count = 0;
            for (size_t at = log.find("global new-nick cap"); at != std::string::npos;
                 at = log.find("global new-nick cap", at + 1))
                ++count;
            check(count == 1, "the global cap logs once per window when it trips");
        }
        check(first.find("status=ok\n") != std::string::npos &&
                  second.find("status=ok\n") != std::string::npos,
              "first two global registrations succeed");
        check(third.find("status=rate_limited\n") != std::string::npos &&
                  fourth.find("status=rate_limited\n") != std::string::npos,
              "the daily cap stops further new nicks");
    }
    {
        const fs::path rate_dir = dir / "limit-requests";
        fs::create_directories(rate_dir);
        id::RegistryConfig limited = config;
        limited.dir = rate_dir.string() + "/";
        limited.registrations_per_ip_per_day = 10;
        limited.registrations_per_day = 100;
        limited.requests_per_ip_per_minute = 2;
        id::Registry rate_registry;
        check(rate_registry.Open(limited, &error), "open registry with a request rate flag");
        check(Claim(rate_registry, owner, "ReqOne", "0123456789ABCDE8").find("status=ok\n") != std::string::npos &&
                  Claim(rate_registry, owner, "ReqTwo", "0123456789ABCDE9").find("status=ok\n") != std::string::npos &&
                  Claim(rate_registry, owner, "ReqThree", "0123456789ABCDEA").find("status=rate_limited\n") !=
                      std::string::npos,
              "the per-minute request flag limits after its count");
    }
    {
        const fs::path order_dir = dir / "limit-order";
        fs::create_directories(order_dir);
        id::RegistryConfig limited = config;
        limited.dir = order_dir.string() + "/";
        limited.registrations_per_ip_per_day = 1;
        limited.registrations_per_day = 2;
        limited.requests_per_ip_per_minute = 100;
        id::Registry order_registry;
        check(order_registry.Open(limited, &error), "open registry for the per-address order check");
        const std::string first = Claim(order_registry, owner, "AddrOne", "0123456789ABCDEB", "10.0.0.1");
        const std::string second = Claim(order_registry, owner, "AddrTwo", "0123456789ABCDEC", "10.0.0.1");
        const std::string third = Claim(order_registry, visitor, "AddrThree", "0123456789ABCDED", "10.0.0.2");
        const std::string fourth = Claim(order_registry, owner, "AddrFour", "0123456789ABCDEE", "10.0.0.3");
        check(first.find("status=ok\n") != std::string::npos &&
                  second.find("status=rate_limited\n") != std::string::npos,
              "the per-address daily limit rejects a second new nick");
        check(third.find("status=ok\n") != std::string::npos,
              "a rejected per-address attempt does not spend the global cap");
        check(fourth.find("status=rate_limited\n") != std::string::npos,
              "the global cap still stops the third address after two new nicks");
    }
    {
        const fs::path retry_dir = dir / "limit-retry";
        fs::create_directories(retry_dir);
        id::RegistryConfig limited = config;
        limited.dir = retry_dir.string() + "/";
        limited.registrations_per_ip_per_day = 1;
        limited.registrations_per_day = 100;
        limited.requests_per_ip_per_minute = 100;
        id::Registry retry_registry;
        check(retry_registry.Open(limited, &error), "open registry for the rejected-claim allowance check");
        fs::create_directory(retry_dir / "identity_db.txt.tmp");
        check(Claim(retry_registry, owner, "RetryOne", "0123456789ABCDEF", "10.1.0.1")
                      .find("status=storage_error\n") != std::string::npos,
              "a claim whose save fails is rejected");
        fs::remove(retry_dir / "identity_db.txt.tmp");
        check(Claim(retry_registry, owner, "RetryTwo", "0123456789ABCDE0", "10.1.0.1")
                      .find("status=ok\n") != std::string::npos,
              "a rejected claim does not spend the address daily allowance");
    }
    {
        const fs::path open_dir = dir / "limit-open";
        fs::create_directories(open_dir);
        id::RegistryConfig limited = config;
        limited.dir = open_dir.string() + "/";
        limited.registrations_per_ip_per_day = 10;
        limited.registrations_per_day = 0;
        limited.requests_per_ip_per_minute = 100;
        id::Registry open_registry;
        check(open_registry.Open(limited, &error), "open registry with the global new-nick cap off");
        const std::string first = Claim(open_registry, owner, "OpenOne", "0123456789ABCDEP", "10.1.1.1");
        const std::string second = Claim(open_registry, owner, "OpenTwo", "0123456789ABCDEQ", "10.1.1.1");
        check(first.find("status=ok\n") != std::string::npos &&
                  second.find("status=ok\n") != std::string::npos,
              "a zero daily cap allows more than one new nick");
    }
    {
        const fs::path global_dir = dir / "limit-global";
        fs::create_directories(global_dir);
        id::RegistryConfig limited = config;
        limited.dir = global_dir.string() + "/";
        limited.registrations_per_ip_per_day = 2;
        limited.registrations_per_day = 1;
        limited.requests_per_ip_per_minute = 100;
        id::Registry global_registry;
        check(global_registry.Open(limited, &error), "open registry for the global-refusal allowance check");
        const std::string first = Claim(global_registry, owner, "GlobOne", "0123456789ABCDER", "10.2.0.1");
        const std::string second = Claim(global_registry, owner, "GlobTwo", "0123456789ABCDES", "10.2.0.1");
        check(first.find("status=ok\n") != std::string::npos &&
                  second.find("status=rate_limited\n") != std::string::npos &&
                  id::RegistryLimitsProbe::AddressCount(global_registry, "10.2.0.1", id::NowUnix()) == 1,
              "a global-cap refusal does not spend the address daily allowance");
    }
    fs::remove_all(dir);
    std::printf("identity registry limits: %d failure(s)\n", failures);
    return failures ? 1 : 0;
}

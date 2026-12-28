// Standalone, from this folder: clang++ -std=c++20 identity_registry_limits_test.cpp
// identity_registry.cpp ../../../../thirdparty/monocypher/monocypher.c -o identity_registry_limits_test
#include "identity_display.h"
#include "identity_key_file.h"
#include "identity_registry.h"
#include "../sqlite_store.h"
#include "../test_log_capture.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <thread>
#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace id = larecomp::identity;
namespace fs = std::filesystem;

namespace larecomp::identity {
struct RegistryLimitsProbe {
    static void LogRefusals(Registry& registry, int64_t now) {
        std::lock_guard<std::mutex> lk(registry.mtx_);
        registry.LogRefusals(now);
    }
    static int AddressCount(Registry& registry, const std::string& ip, int64_t now) {
        const auto it = registry.register_ip_rate_.find(ip);
        if (it == registry.register_ip_rate_.end()) return 0;
        if (now < it->second.first || now - it->second.first >= 86400) return 0;
        return it->second.second;
    }
};
}  // namespace larecomp::identity

// "norm=display;" of every nick in a folder's database.
static std::string Nicks(const fs::path& dir) {
    larecomp::online::SqliteDb db;
    larecomp::online::SqliteStatement s;
    std::string all;
    bool row = false;
    if (!db.Open(dir / "identity.sqlite3", true) ||
        !db.Prepare(s, "SELECT norm, display, last_seen FROM nicks ORDER BY norm;"))
        return "cannot read";
    while (s.Step(&row) && row) all += s.ColumnText(0) + "=" + s.ColumnText(1) + "@" + s.ColumnText(2) + ";";
    return all;
}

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

static std::string NextSalt() {
    static int next = 1000;
    char salt[17];
    std::snprintf(salt, sizeof(salt), "%016X", next++);
    return salt;
}

static std::string Recover(id::Registry& registry, const id::KeyPair& key, const std::string& nick,
                           const std::string& code, const std::string& salt,
                           const std::string& peer = "127.0.0.1") {
    const int64_t now = id::NowUnix();
    const std::string pub = id::ToHex(key.pub, 32);
    uint8_t sig[64];
    id::Sign(sig, key, id::RequestMessage("recover", nick, pub, now, salt, id::CanonicalCode(code)));
    return registry.Handle("op=recover\nnick=" + nick + "\npubkey=" + pub + "\ntime=" +
                               std::to_string(now) + "\nsalt=" + salt + "\nsig=" +
                               id::ToHex(sig, sizeof(sig)) + "\ncode=" + code + "\n", peer);
}

static std::string ClaimValue(const std::string& reply, const char* name) {
    std::map<std::string, std::string> fields;
    id::ParseFields(reply, fields);
    const auto it = fields.find(name);
    return it == fields.end() ? std::string() : it->second;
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
                  defaults.registrations_per_day == 0,
              "by default an address registers 50 new nicks a day and the whole server has no cap");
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
    auto open_one = std::make_unique<id::Registry>();
    id::Registry& registry = *open_one;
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
    const std::string contents = Nicks(dir);
    check(contents.find("player=ABCDEFGHIJKLMNO@") != std::string::npos &&
              contents.find('\x01') == std::string::npos, "the database holds the cleaned display");
    const size_t before = registry.size();
    larecomp::online::SqliteTestFailNextWrite();
    check(Claim(registry, visitor, "storagefail", "0123456789ABCDE1").find("status=ok\n") ==
              std::string::npos && registry.size() == before,
          "failed registry save does not issue a successful claim");
    check(Nicks(dir) == contents, "failed registry save leaves the database as it was");
    check(fs::exists(dir / "identity_master.key.bak"), "signing key has a backup");
    {
        // An owner claiming its own nick again does not rewrite the database while the stored
        // last_seen is recent; a new nick, or a changed display, is written at once.
        const fs::path rdir = dir / "reclaim";
        fs::create_directories(rdir);
        id::RegistryConfig rconfig;
        rconfig.expire_sec = 2;
        rconfig.dir = rdir.string() + "/";
        std::string rerror;
        id::Registry reg;
        uint8_t seed[32] = {3};
        const auto key = id::KeyPairFromSeed(seed);
        auto read_db = [&] { return Nicks(rdir); };
        check(reg.Open(rconfig, &rerror), "open registry for the re-claim check");
        check(Claim(reg, key, "fresh", "1000000000000001").find("status=ok\n") != std::string::npos,
              "first claim of a nick");
        const std::string first = read_db();
        std::this_thread::sleep_for(std::chrono::milliseconds(1200));
        check(Claim(reg, key, "fresh", "1000000000000002").find("status=ok\n") != std::string::npos,
              "owner claims its nick again");
        check(read_db() == first, "re-claim within the gap does not rewrite the database");
        std::this_thread::sleep_for(std::chrono::milliseconds(1900));
        check(!reg.Lookup("fresh").expired, "a skipped write still protects the nick");
        id::Registry restart;
        check(restart.Open(rconfig, &rerror) && !restart.Lookup("fresh").expired,
              "a skipped write still protects the nick after restart");
        check(Claim(reg, key, "FRESH", "1000000000000003").find("status=ok\n") != std::string::npos,
              "owner changes the case of its nick");
        const std::string changed = read_db();
        check(changed != first && changed.find("FRESH") != std::string::npos,
              "a changed display is written at once");
        uint8_t seed2[32] = {4};
        const auto other = id::KeyPairFromSeed(seed2);
        check(Claim(reg, other, "newcomer", "1000000000000004").find("status=ok\n") != std::string::npos,
              "a new nick registers");
        check(read_db().find("newcomer=") != std::string::npos, "a new nick is on disk at once");
        id::Registry reopened;
        check(reopened.Open(rconfig, &rerror) && reopened.size() == 2,
              "a registry opened from the files holds both claims");
        // One carrier address registers up to the per-address default, then is refused.
        {
            const fs::path cdir = dir / "carrier";
            fs::create_directories(cdir);
            id::RegistryConfig cconfig;
            cconfig.dir = cdir.string() + "/";
            id::Registry carrier;
            std::string cerror;
            check(carrier.Open(cconfig, &cerror), "open registry for the carrier check");
            int accepted = 0;
            for (int i = 0; i < 50; ++i) {
                uint8_t s[32] = {9, static_cast<uint8_t>(i)};
                char salt[17];
                std::snprintf(salt, sizeof(salt), "%016d", 2000 + i);
                if (Claim(carrier, id::KeyPairFromSeed(s), "carrier" + std::to_string(i), salt,
                          "203.0.113.7").find("status=ok\n") != std::string::npos)
                    ++accepted;
            }
            check(accepted == 50, "50 new nicks from one address are accepted");
            uint8_t s[32] = {9, 200};
            check(Claim(carrier, id::KeyPairFromSeed(s), "carrier-extra", "3000000000000000",
                        "203.0.113.7").find("status=rate_limited\n") != std::string::npos,
                  "the 51st new nick from one address is refused");
        }
        // The stored last_seen older than the gap is refreshed.
        id::RegistryConfig quick = rconfig;
        quick.last_seen_save_gap_sec = 0;
        id::Registry always;
        check(always.Open(quick, &rerror), "open registry with no gap");
        const std::string before_always = read_db();
        std::this_thread::sleep_for(std::chrono::milliseconds(1200));
        check(Claim(always, key, "FRESH", "1000000000000005").find("status=ok\n") != std::string::npos,
              "claim with no gap");
        check(read_db() != before_always, "a stored last_seen older than the gap is written");
    }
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
        larecomp::online::SqliteTestFailNextWrite();
        check(Claim(retry_registry, owner, "RetryOne", "0123456789ABCDEF", "10.1.0.1")
                      .find("status=storage_error\n") != std::string::npos,
              "a claim whose save fails is rejected");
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
    open_one.reset();  // Windows does not delete an open database
    fs::remove_all(dir);
    {
        // Refused requests are logged as counts, one line a minute at most, with no name or address.
        const fs::path refused_dir = dir / "refused";
        fs::create_directories(refused_dir);
        id::RegistryConfig cfg = config;
        cfg.dir = refused_dir.string() + "/";
        cfg.requests_per_ip_per_minute = 4;
        id::Registry registry;
        check(registry.Open(cfg, &error), "open registry for the refusal line");
        const std::string key(64, 'a'), sig(128, 'b');
        const auto ask = [&](const std::string& nick, const std::string& time) {
            registry.Handle("op=claim\nnick=" + nick + "\npubkey=" + key + "\ntime=" + time + "\nsalt=0123456789abcdef\nsig=" +
                                sig + "\n", "203.0.113.9");
        };
        TestLogCapture capture(dir / "refused.log");
        check(capture.good(), "capture the refusal line");
        ask("---", "1");
        ask("Secretname", "1");
        ask("Secretname", "1");
        ask("Secretname", std::to_string(id::NowUnix()));
        ask("Secretname", "1");  // the fifth in a minute
        const int64_t later = id::NowUnix() + 61;
        id::RegistryLimitsProbe::LogRefusals(registry, later);
        id::RegistryLimitsProbe::LogRefusals(registry, later + 61);  // nothing new: no line
        const std::string log = capture.Finish();
        size_t lines = 0;
        for (size_t at = log.find("identity: refused:"); at != std::string::npos; at = log.find("identity: refused:", at + 1))
            ++lines;
        check(lines == 2, "one line at the first refusal, one a minute later, none when nothing is new");
        check(log.find("identity: refused: bad_nick=1") != std::string::npos, "the first refusal is written at once");
        check(log.find("identity: refused: bad_clock=2 bad_signature=1 rate_requests=1") != std::string::npos,
              "the rest are counted by reason");
        check(log.find("Secretname") == std::string::npos && log.find("203.0.113") == std::string::npos,
              "no name and no address");
    }
    {
        // Reserved names without a key: nobody registers or takes them over, and comparison uses NormalizeNick.
        const fs::path rdir = dir / "reserved-nokey";
        fs::create_directories(rdir);
        id::RegistryConfig cfg = config;
        cfg.dir = rdir.string() + "/";
        cfg.registrations_per_ip_per_day = 100;
        cfg.reserved_names = {{"Quartz", ""}, {"Lion", ""}};
        id::Registry registry;
        check(registry.Open(cfg, &error), "open registry with a reserved name and no key");
        check(Claim(registry, owner, "Quartz", NextSalt()).find("status=taken\n") != std::string::npos,
              "a reserved name without a key cannot be registered");
        for (const char* look_alike : {"quartz", "QU4RTZ", "Q u a r t z", "Quartz_"}) {
            check(Claim(registry, visitor, look_alike, NextSalt()).find("status=taken\n") != std::string::npos,
                  "a look-alike normalized to the reserved name is refused");
        }
        for (const char* look_alike : {"L1on", "L!on", "Llon", "LION"}) {
            check(Claim(registry, visitor, look_alike, NextSalt()).find("status=taken\n") != std::string::npos,
                  "the l, I and 1 look-alikes are compared as the same reserved name");
        }
        check(Claim(registry, owner, "Quartz2", NextSalt()).find("status=ok\n") != std::string::npos,
              "a name with something added behind is not the reserved one");
        check(registry.Lookup("Quartz").reserved && registry.Lookup("QU4RTZ").reserved &&
                  !registry.Lookup("Quartz2").reserved,
              "the lookup reports reserved names after normalization only");
    }
    {
        // Reserved names with a listed key: only that key registers and claims, and its ticket stays version 1.
        const fs::path rdir = dir / "reserved-key";
        fs::create_directories(rdir);
        id::RegistryConfig cfg = config;
        cfg.dir = rdir.string() + "/";
        cfg.registrations_per_ip_per_day = 100;
        cfg.reserved_names = {{"Mascot", id::Fingerprint(owner.pub)}};
        id::Registry registry;
        check(registry.Open(cfg, &error), "open registry with a reserved name and its key");
        check(Claim(registry, visitor, "Mascot", NextSalt()).find("status=taken\n") != std::string::npos,
              "a reserved name with a key refuses another key");
        const std::string listed = Claim(registry, owner, "MASCOT", NextSalt());
        check(listed.find("status=ok\n") != std::string::npos,
              "the listed key registers its reserved name");
        check(Claim(registry, visitor, "Mascot", NextSalt()).find("status=taken\n") != std::string::npos,
              "another key cannot claim it once the listed key holds it");
        std::string ticket_hex = ClaimValue(listed, "ticket");
        id::Ticket ticket{};
        check(ticket_hex.size() == sizeof(ticket) * 2 &&
                  id::FromHex(ticket_hex, reinterpret_cast<uint8_t*>(&ticket), sizeof(ticket)) &&
                  ticket.body.version == id::kTicketVersion &&
                  id::CheckTicket(registry.public_key(), ticket, id::NowUnix()),
              "the listed key receives a valid ticket of the current protocol version");
    }
    {
        // An existing reserved name: its holder keeps it when its key is listed or none is given;
        // with another key listed, the old holder is refused from then on and the listed key may claim it.
        const fs::path rdir = dir / "reserved-existing";
        fs::create_directories(rdir);
        id::RegistryConfig first = config;
        first.dir = rdir.string() + "/";
        first.registrations_per_ip_per_day = 100;
        std::string no_key_code;
        {
            id::Registry registry;
            check(registry.Open(first, &error), "open registry before the reserved names exist");
            const std::string relic = Claim(registry, owner, "Relic", NextSalt());
            const std::string no_key = Claim(registry, visitor, "OpenNoKey", NextSalt());
            const std::string held = Claim(registry, owner, "HeldByListed", NextSalt());
            check(relic.find("status=ok\n") != std::string::npos &&
                      no_key.find("status=ok\n") != std::string::npos &&
                      held.find("status=ok\n") != std::string::npos,
                  "three nicks are registered before they are reserved");
            no_key_code = ClaimValue(no_key, "recovery");
        }
        id::RegistryConfig cfg = first;
        cfg.reserved_names = {
            {"Relic", id::Fingerprint(visitor.pub)},
            {"OpenNoKey", ""},
            {"HeldByListed", id::Fingerprint(owner.pub)},
            {"AbsentWithKey", id::Fingerprint(visitor.pub)},
        };
        id::Registry registry;
        std::string open_log;
        {
            TestLogCapture capture(dir / "reserved-existing.log");
            check(capture.good(), "capture the reserved names startup log");
            check(registry.Open(cfg, &error), "reopen with reserved names over registered ones");
            open_log = capture.Finish();
        }
        check(open_log.find("reserved name \"OpenNoKey\" is kept by its current holder") != std::string::npos,
              "the log at start says a holder without a listed key keeps its reserved name");
        check(open_log.find("reserved name \"HeldByListed\" is kept by its current holder") != std::string::npos,
              "the log at start says a holder whose key is listed keeps its reserved name");
        const std::string expected_mismatch =
            "reserved name \"Relic\" is held by key " + id::Fingerprint(owner.pub) +
            ", not the listed key " + id::Fingerprint(visitor.pub);
        check(open_log.find(expected_mismatch) != std::string::npos,
              "the log at start names the listed key of a reserved name held by another key");
        check(Claim(registry, owner, "Relic", NextSalt()).find("status=taken\n") != std::string::npos,
              "the old holder of a reserved name is refused after another key is listed");
        check(Claim(registry, owner, "Relic", NextSalt()).find("ticket=") == std::string::npos,
              "the refused old holder receives no ticket");
        check(Claim(registry, visitor, "Relic", NextSalt()).find("status=ok\n") != std::string::npos &&
                  registry.Lookup("Relic").fingerprint == id::Fingerprint(visitor.pub),
              "the listed key claims the reserved name from the old holder");
        check(Claim(registry, owner, "Relic", NextSalt()).find("status=taken\n") != std::string::npos,
              "the old holder stays refused after the listed key owns the name");
        check(Claim(registry, owner, "OpenNoKey", NextSalt()).find("status=taken\n") != std::string::npos &&
                  Claim(registry, visitor, "OpenNoKey", NextSalt()).find("status=ok\n") != std::string::npos,
              "a reserved name with no key keeps its current holder and refuses others");
        check(Recover(registry, owner, "OpenNoKey", no_key_code, NextSalt(), "198.51.100.1").find("status=taken\n") !=
                  std::string::npos,
              "a reserved name with no key refuses a recovery code from another key");
        check(Recover(registry, visitor, "OpenNoKey", no_key_code, NextSalt(), "198.51.100.2").find("status=already_yours\n") !=
                  std::string::npos,
              "the holder asking to recover its own reserved name is told it is already theirs");
        check(Claim(registry, owner, "HeldByListed", NextSalt()).find("status=ok\n") != std::string::npos,
              "a reserved name whose listed key holds it stays with that key");
        check(Claim(registry, visitor, "HeldByListed", NextSalt()).find("status=taken\n") != std::string::npos,
              "another key cannot claim it");
        check(Claim(registry, owner, "AbsentWithKey", NextSalt()).find("status=taken\n") != std::string::npos &&
                  Claim(registry, visitor, "AbsentWithKey", NextSalt()).find("status=ok\n") != std::string::npos,
              "a reserved name with a key cannot be registered by another key, and the listed key may register it");
    }
    {
        // Recovery codes and expiry: a reserved name only goes to its listed key, and a listed key's name never expires.
        const fs::path rdir = dir / "reserved-expiry";
        fs::create_directories(rdir);
        id::RegistryConfig first = config;
        first.dir = rdir.string() + "/";
        first.registrations_per_ip_per_day = 100;
        first.expire_sec = 0;
        first.last_seen_save_gap_sec = 0;
        std::string old_code, handled_code;
        {
            id::Registry registry;
            check(registry.Open(first, &error), "open registry before the expiry reservations");
            const std::string old_other = Claim(registry, owner, "OldOtherKey", NextSalt());
            const std::string held = Claim(registry, owner, "HeldListed", NextSalt());
            const std::string no_key = Claim(registry, visitor, "OldNoKey", NextSalt());
            check(old_other.find("status=ok\n") != std::string::npos && held.find("status=ok\n") != std::string::npos &&
                      no_key.find("status=ok\n") != std::string::npos,
                  "names are registered before the expiry reservations");
            old_code = ClaimValue(old_other, "recovery");
            handled_code = ClaimValue(held, "recovery");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1200));
        id::RegistryConfig second = first;
        second.reserved_names = {
            {"OldOtherKey", id::Fingerprint(visitor.pub)},
            {"HeldListed", id::Fingerprint(owner.pub)},
            {"OldNoKey", ""},
        };
        uint8_t third_seed[32] = {7};
        const id::KeyPair third = id::KeyPairFromSeed(third_seed);
        id::Registry registry;
        check(registry.Open(second, &error), "reopen with reserved names after the expiry time");
        check(!registry.Lookup("HeldListed").expired,
              "a reserved name held by its listed key does not expire");
        check(registry.Lookup("OldOtherKey").expired && registry.Lookup("OldNoKey").expired,
              "the other names did expire");
        check(Claim(registry, third, "OldOtherKey", NextSalt()).find("status=taken\n") != std::string::npos,
              "another key cannot take over an expired reserved name");
        check(Claim(registry, owner, "OldOtherKey", NextSalt()).find("status=taken\n") != std::string::npos,
              "the old holder cannot claim an expired reserved name once another key is listed");
        check(Recover(registry, third, "OldOtherKey", old_code, NextSalt(), "198.51.100.3").find("status=taken\n") !=
                  std::string::npos,
              "a recovery code cannot move a reserved name to a key that is not listed");
        check(Recover(registry, visitor, "OldOtherKey", old_code, NextSalt(), "198.51.100.4").find("status=pending\n") !=
                  std::string::npos,
              "the listed key may receive its reserved name by recovery code");
        check(Claim(registry, visitor, "OldOtherKey", NextSalt()).find("status=ok\n") != std::string::npos &&
                  registry.Lookup("OldOtherKey").fingerprint == id::Fingerprint(visitor.pub),
              "the listed key takes over the expired reserved name");
        check(!registry.Lookup("OldOtherKey").expired,
              "the reserved name no longer expires once its listed key holds it");
        check(Claim(registry, owner, "OldOtherKey", NextSalt()).find("status=taken\n") != std::string::npos,
              "the old holder is refused after the listed key took over");
        check(Claim(registry, visitor, "OldNoKey", NextSalt()).find("status=ok\n") != std::string::npos,
              "a reserved name without a key still lets its current holder keep it after expiry");
        check(Recover(registry, owner, "OldNoKey", "WRONG-CODE", NextSalt(), "198.51.100.5").find("status=bad_code\n") !=
                  std::string::npos,
              "a wrong recovery code still answers bad_code");
        check(Recover(registry, owner, "HeldListed", handled_code, NextSalt(), "198.51.100.6").find("status=already_yours\n") !=
                  std::string::npos,
              "the listed holder recovering its own reserved name is told it is already theirs");
    }
    {
        // Invalid reserved entries passed directly are refused when the registry opens.
        const fs::path rdir = dir / "reserved-invalid-config";
        fs::create_directories(rdir);
        id::RegistryConfig cfg = config;
        cfg.dir = rdir.string() + "/";
        cfg.reserved_names = {{"Same", ""}, {"S4me", ""}};
        id::Registry duplicate;
        check(!duplicate.Open(cfg, &error) && error.find("more than once") != std::string::npos,
              "two reserved names equal after NormalizeNick refuse to open");
        cfg.reserved_names = {{"BadKey", "xyz"}};
        id::Registry bad_key;
        check(!bad_key.Open(cfg, &error) && error.find("fingerprint") != std::string::npos,
              "a reserved entry with a bad fingerprint refuses to open");
    }
    std::printf("identity registry limits: %d failure(s)\n", failures);
    return failures ? 1 : 0;
}

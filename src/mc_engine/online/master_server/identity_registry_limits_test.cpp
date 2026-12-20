// Standalone, from this folder: clang++ -std=c++20 identity_registry_limits_test.cpp
// identity_registry.cpp ../../../../thirdparty/monocypher/monocypher.c -o identity_registry_limits_test
#include "identity_display.h"
#include "identity_key_file.h"
#include "identity_registry.h"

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

static std::string Claim(id::Registry& registry, const id::KeyPair& key, const std::string& nick,
                         const std::string& salt) {
    const int64_t now = id::NowUnix();
    const std::string pub = id::ToHex(key.pub, 32);
    uint8_t sig[64];
    id::Sign(sig, key, id::RequestMessage("claim", nick, pub, now, salt, ""));
    return registry.Handle("op=claim\nnick=" + nick + "\npubkey=" + pub + "\ntime=" +
                               std::to_string(now) + "\nsalt=" + salt + "\nsig=" +
                               id::ToHex(sig, sizeof(sig)) + "\n", "127.0.0.1");
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    int failures = 0;
    auto check = [&](bool ok, const char* name) {
        if (!ok) { std::printf("FAIL: %s\n", name); ++failures; }
    };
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
    fs::remove_all(dir);
    std::printf("identity registry limits: %d failure(s)\n", failures);
    return failures ? 1 : 0;
}

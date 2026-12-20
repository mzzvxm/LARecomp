// Host test of the master's nick registry start-up safety: a missing,
// truncated, wrong-header or unparseable database never becomes a partial
// registry, falls back to a complete backup, and refuses to start when no
// complete copy exists.
//
//   cmake --build <build dir> --target larecomp_identity_registry_startup_test
//   <build dir>/larecomp_identity_registry_startup_test
//

#include "identity_registry.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace id = larecomp::identity;
namespace fs = std::filesystem;

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL: %s\n", what.c_str());
    }
}

std::string ReadAll(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void WriteAll(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

id::RegistryConfig ConfigFor(const fs::path& dir) {
    id::RegistryConfig config;
    config.dir = dir.string() + "/";
    return config;
}

void WriteKey(const fs::path& dir) {
    uint8_t seed[32];
    for (size_t i = 0; i < sizeof(seed); ++i) seed[i] = static_cast<uint8_t>(i + 1);
    WriteAll(dir / "identity_master.key", id::ToHex(seed, sizeof(seed)) + "\n");
}

std::string RecordLine(const std::string& norm, const std::string& display,
                       const id::KeyPair& key, int64_t now) {
    return norm + "\t" + display + "\t" + id::ToHex(key.pub, 32) + "\t" + std::to_string(now) +
           "\t" + std::to_string(now) + "\t" + id::RecoveryHash(norm, "CODE") + "\t\t0\n";
}

std::string ClaimRequest(const id::KeyPair& key, const std::string& nick) {
    const int64_t now = id::NowUnix();
    const std::string pub = id::ToHex(key.pub, 32);
    const std::string salt = "0123456789ABCDEF";
    uint8_t sig[64];
    id::Sign(sig, key, id::RequestMessage("claim", nick, pub, now, salt, ""));
    return "op=claim\nnick=" + nick + "\npubkey=" + pub + "\ntime=" + std::to_string(now) +
           "\nsalt=" + salt + "\nsig=" + id::ToHex(sig, sizeof(sig)) + "\n";
}

bool Claim(id::Registry& registry, const id::KeyPair& key, const std::string& nick) {
    return registry.Handle(ClaimRequest(key, nick), "127.0.0.1").find("status=ok\n") !=
           std::string::npos;
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const fs::path root = fs::temp_directory_path() /
        ("larecomp_identity_startup_" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root);
    uint8_t seed_a[32] = {1}, seed_b[32] = {2}, seed_c[32] = {3};
    const id::KeyPair owner = id::KeyPairFromSeed(seed_a);
    const id::KeyPair other = id::KeyPairFromSeed(seed_b);
    const id::KeyPair newer = id::KeyPairFromSeed(seed_c);
    const int64_t now = id::NowUnix();
    const std::string header = "# larecomp nick registry v1\n";
    const std::string player_line = RecordLine("player", "Player", owner, now);
    const std::string other_line = RecordLine("other", "Other", other, now);

    auto make_case = [&](const char* name) {
        const fs::path dir = root / name;
        fs::create_directories(dir);
        WriteKey(dir);
        return dir;
    };

    {
        const fs::path dir = make_case("fresh");
        id::Registry registry;
        std::string error;
        Check(registry.Open(ConfigFor(dir), &error) && registry.size() == 0,
              "a fresh data folder starts with an empty registry");
        Check(Claim(registry, owner, "Player"), "a claim on a fresh registry succeeds");
        const std::string saved = ReadAll(dir / "identity_db.txt");
        Check(saved.rfind(header, 0) == 0 && saved.find("player\tPlayer\t") != std::string::npos,
              "the saved registry starts with the header and holds the record");
        id::Registry reopened;
        Check(reopened.Open(ConfigFor(dir), &error) && reopened.size() == 1,
              "a complete registry reloads");
    }

    {
        const fs::path dir = make_case("bad-header-no-backup");
        const std::string bad = "# larecomp nick registry v2\n" + player_line;
        WriteAll(dir / "identity_db.txt", bad);
        id::Registry registry;
        std::string error;
        Check(!registry.Open(ConfigFor(dir), &error) &&
                  error.find("identity_db.txt") != std::string::npos,
              "a bad header with no backup refuses to start");
        Check(ReadAll(dir / "identity_db.txt") == bad,
              "a refused bad header leaves the database untouched");
    }

    {
        const fs::path dir = make_case("missing-header-no-backup");
        const std::string bad = player_line;
        WriteAll(dir / "identity_db.txt", bad);
        id::Registry registry;
        std::string error;
        Check(!registry.Open(ConfigFor(dir), &error),
              "a database without its header refuses to start");
    }

    {
        const fs::path dir = make_case("unparseable-line-no-backup");
        const std::string bad = header + player_line + "this is not a record\n";
        WriteAll(dir / "identity_db.txt", bad);
        id::Registry registry;
        std::string error;
        Check(!registry.Open(ConfigFor(dir), &error) &&
                  error.find("line 3") != std::string::npos,
              "an unparseable line refuses to start instead of dropping it");
        Check(ReadAll(dir / "identity_db.txt") == bad,
              "a refused unparseable database is left untouched");
    }

    {
        const fs::path dir = make_case("truncated-no-backup");
        std::string truncated = header + player_line;
        truncated.resize(truncated.size() - 5);
        WriteAll(dir / "identity_db.txt", truncated);
        id::Registry registry;
        std::string error;
        Check(!registry.Open(ConfigFor(dir), &error),
              "a truncated trailing record refuses to start");
    }

    {
        const fs::path dir = make_case("empty-file-no-backup");
        WriteAll(dir / "identity_db.txt", "");
        id::Registry registry;
        std::string error;
        Check(!registry.Open(ConfigFor(dir), &error),
              "an existing empty database file refuses to start");
    }

    {
        const fs::path dir = make_case("missing-primary-valid-backup");
        const std::string backup_text = header + player_line;
        WriteAll(dir / "identity_db.txt.bak", backup_text);
        id::Registry registry;
        std::string error;
        Check(registry.Open(ConfigFor(dir), &error) && registry.size() == 1,
              "a missing primary falls back to a complete backup");
        Check(ReadAll(dir / "identity_db.txt") == backup_text,
              "the backup restores the missing primary");
        Check(Claim(registry, newer, "newer"), "a claim after the fallback succeeds");
        const std::string saved = ReadAll(dir / "identity_db.txt");
        Check(saved.find("player\tPlayer\t") != std::string::npos &&
                  saved.find("newer\tnewer\t") != std::string::npos,
              "saving after the fallback keeps every backup record");
    }

    {
        const fs::path dir = make_case("bad-header-valid-backup");
        const std::string backup_text = header + player_line;
        WriteAll(dir / "identity_db.txt.bak", backup_text);
        WriteAll(dir / "identity_db.txt", header + other_line + "broken line\n");
        id::Registry registry;
        std::string error;
        Check(registry.Open(ConfigFor(dir), &error) && registry.size() == 1,
              "a damaged primary falls back to the backup");
        Check(ReadAll(dir / "identity_db.txt") == backup_text,
              "fallback restores the primary from the backup without rotating the damage");
        Check(Claim(registry, newer, "newer"), "a claim after restoring the backup succeeds");
        const std::string saved = ReadAll(dir / "identity_db.txt");
        Check(saved.find("player\tPlayer\t") != std::string::npos &&
                  saved.find("other\tOther\t") == std::string::npos &&
                  saved.find("newer\tnewer\t") != std::string::npos,
              "the backup records survive the next save and damaged records are not invented");
    }

    {
        const fs::path dir = make_case("unparseable-line-valid-backup");
        const std::string backup_text = header + player_line;
        WriteAll(dir / "identity_db.txt.bak", backup_text);
        WriteAll(dir / "identity_db.txt", header + other_line + "bad\tline\n");
        id::Registry registry;
        std::string error;
        Check(registry.Open(ConfigFor(dir), &error) && registry.size() == 1,
              "a partial primary falls back to the complete backup");
        Check(ReadAll(dir / "identity_db.txt") == backup_text,
              "fallback from a partial primary restores the complete backup");
        Check(Claim(registry, newer, "newer"), "saving after partial-primary fallback succeeds");
        const std::string saved = ReadAll(dir / "identity_db.txt");
        Check(saved.find("player\tPlayer\t") != std::string::npos &&
                  saved.find("other\tOther\t") == std::string::npos,
              "a partial primary is never saved over the good backup records");
    }

    {
        const fs::path dir = make_case("two-damaged");
        const std::string bad_primary = "# wrong header\n" + player_line;
        const std::string bad_backup = header + "corrupt\n";
        WriteAll(dir / "identity_db.txt", bad_primary);
        WriteAll(dir / "identity_db.txt.bak", bad_backup);
        id::Registry registry;
        std::string error;
        Check(!registry.Open(ConfigFor(dir), &error) &&
                  error.find("identity_db.txt.bak") != std::string::npos,
              "two damaged copies refuse to start and name the backup");
        Check(ReadAll(dir / "identity_db.txt") == bad_primary &&
                  ReadAll(dir / "identity_db.txt.bak") == bad_backup,
              "refusing two damaged copies changes neither file");
    }

    {
        const fs::path dir = make_case("missing-primary-damaged-backup");
        const std::string bad_backup = header + "corrupt\n";
        WriteAll(dir / "identity_db.txt.bak", bad_backup);
        id::Registry registry;
        std::string error;
        Check(!registry.Open(ConfigFor(dir), &error),
              "a missing primary with a damaged backup refuses to start");
        Check(ReadAll(dir / "identity_db.txt.bak") == bad_backup &&
                  !fs::exists(dir / "identity_db.txt"),
              "a damaged backup is not replaced or promoted");
    }

    {
        const fs::path dir = make_case("good-primary-damaged-backup");
        const std::string primary = header + player_line;
        WriteAll(dir / "identity_db.txt", primary);
        WriteAll(dir / "identity_db.txt.bak", "not a database\n");
        id::Registry registry;
        std::string error;
        Check(registry.Open(ConfigFor(dir), &error) && registry.size() == 1,
              "a good primary opens even when its backup is damaged");
    }

    fs::remove_all(root);
    std::printf("identity registry startup: %d check(s), %d failure(s)\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}

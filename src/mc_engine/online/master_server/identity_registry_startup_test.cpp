// Host test of the master's nick registry start-up safety: a missing,
// truncated, wrong-header or unparseable database never becomes a partial
// registry, falls back to a complete backup, and refuses to start when no
// complete copy exists.
//
//   cmake --build <build dir> --target larecomp_identity_registry_startup_test
//   <build dir>/larecomp_identity_registry_startup_test
//

#include "identity_registry.h"
#include "../test_log_capture.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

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

int CountDamaged(const fs::path& dir) {
    int count = 0;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().filename().string().rfind("identity_db.txt.damaged-", 0) == 0) ++count;
    }
    return count;
}

std::string DamagedContents(const fs::path& dir) {
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().filename().string().rfind("identity_db.txt.damaged-", 0) == 0)
            return ReadAll(it->path());
    }
    return {};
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
        Check(CountDamaged(dir) == 1 &&
                  DamagedContents(dir) == header + other_line + "broken line\n",
              "a damaged primary is moved aside as a damaged-<time> copy before restoring");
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
        Check(CountDamaged(dir) == 1 &&
                  DamagedContents(dir) == header + other_line + "bad\tline\n",
              "a partial primary is kept aside before restoring the backup");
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

    {
        const fs::path dir = make_case("blank-and-comment-lines");
        WriteAll(dir / "identity_db.txt",
                 header + "\n# a manual note\n" + player_line + "\n# another\n\n");
        id::Registry registry;
        std::string error;
        Check(registry.Open(ConfigFor(dir), &error) && registry.size() == 1 &&
                  CountDamaged(dir) == 0,
              "blank lines and comment lines after the header are tolerated");
    }

    {
        const fs::path dir = make_case("bom-and-header-spaces");
        WriteAll(dir / "identity_db.txt",
                 "\xEF\xBB\xBF# larecomp nick registry v1   \n" + player_line + "# comment\n");
        id::Registry registry;
        std::string error;
        Check(registry.Open(ConfigFor(dir), &error) && registry.size() == 1,
              "a UTF-8 BOM and trailing header spaces are tolerated");
    }

    {
        const fs::path dir = make_case("unreadable-primary-valid-backup");
        fs::create_directories(dir / "identity_db.txt");
        const std::string backup_text = header + player_line;
        WriteAll(dir / "identity_db.txt.bak", backup_text);
        id::Registry registry;
        std::string error;
        Check(!registry.Open(ConfigFor(dir), &error) &&
                  error.find("cannot read") != std::string::npos,
              "an unreadable primary refuses to start instead of using the older backup");
        Check(fs::is_directory(dir / "identity_db.txt") && CountDamaged(dir) == 0 &&
                  ReadAll(dir / "identity_db.txt.bak") == backup_text,
              "an unreadable primary and the backup are left untouched");
    }
#ifndef _WIN32
    if (geteuid() != 0) {
        const fs::path dir = make_case("permission-denied-primary");
        const std::string primary_text = header + player_line;
        const std::string backup_text = header + other_line;
        WriteAll(dir / "identity_db.txt", primary_text);
        WriteAll(dir / "identity_db.txt.bak", backup_text);
        Check(chmod((dir / "identity_db.txt").c_str(), 0000) == 0, "made the primary unreadable");
        id::Registry registry;
        std::string error;
        Check(!registry.Open(ConfigFor(dir), &error) &&
                  error.find("cannot read") != std::string::npos,
              "a permission-denied primary refuses to start");
        Check(chmod((dir / "identity_db.txt").c_str(), 0600) == 0 &&
                  ReadAll(dir / "identity_db.txt") == primary_text && CountDamaged(dir) == 0,
              "a permission-denied primary is not overwritten or moved");
    }
#endif

    {
        const fs::path dir = make_case("pending-multibyte");
        const std::string norm = "jogador\xC3\xA9";
        const std::string display = "Jogador\xC3\xA9";
        const int64_t pending_until = now + 3600;
        const std::string line = norm + "\t" + display + "\t" + id::ToHex(owner.pub, 32) + "\t" +
                                 std::to_string(now) + "\t" + std::to_string(now) + "\t" +
                                 id::RecoveryHash(norm, "CODE") + "\t" +
                                 id::ToHex(newer.pub, 32) + "\t" +
                                 std::to_string(pending_until) + "\n";
        WriteAll(dir / "identity_db.txt", header + line);
        id::Registry registry;
        std::string error;
        Check(registry.Open(ConfigFor(dir), &error) && registry.size() == 1,
              "a saved record with a pending transfer and a multi-byte nick loads");
        Check(registry.Handle(ClaimRequest(newer, display), "127.0.0.1").find("status=pending\n") !=
                  std::string::npos,
              "the pending transfer key and multi-byte nick survived the reload");
    }

    {
        const fs::path dir = make_case("hash-nick-roundtrip");
        id::Registry registry;
        std::string error;
        Check(registry.Open(ConfigFor(dir), &error), "a fresh registry opens for the # nick check");
        Check(Claim(registry, owner, "#racer"), "a nick starting with # can be claimed");
        Check(ReadAll(dir / "identity_db.txt").find("#racer\t") != std::string::npos,
              "a nick starting with # is saved as a record line");
        id::Registry reopened;
        Check(reopened.Open(ConfigFor(dir), &error) && reopened.size() == 1,
              "a saved nick starting with # reloads instead of being dropped as a comment");
        Check(Claim(reopened, owner, "#racer") && Claim(reopened, newer, "Another"),
              "the # nick can claim and save again after reload");
        Check(ReadAll(dir / "identity_db.txt").find("#racer\t") != std::string::npos,
              "a later save keeps the nick starting with #");
    }

    {
        const fs::path dir = make_case("oversized-primary");
        WriteAll(dir / "identity_db.txt", header + player_line);
        fs::resize_file(dir / "identity_db.txt", 64ull * 1024 * 1024 + 1);
        id::Registry registry;
        std::string error;
        Check(!registry.Open(ConfigFor(dir), &error) &&
                  error.find("cannot read") != std::string::npos,
              "an oversized primary refuses to start as a read error");
        Check(fs::file_size(dir / "identity_db.txt") == 64ull * 1024 * 1024 + 1 &&
                  CountDamaged(dir) == 0,
              "an oversized primary is left untouched");
    }

    {
        const fs::path dir = make_case("damaged-hash-record-valid-backup");
        const std::string backup_text = header + RecordLine("#racer", "#racer", owner, now);
        WriteAll(dir / "identity_db.txt.bak", backup_text);
        const std::string damaged = header + "#racer\tRacer\t" + std::string(64, 'a') + "\n";
        WriteAll(dir / "identity_db.txt", damaged);
        id::Registry registry;
        std::string error;
        Check(registry.Open(ConfigFor(dir), &error) && registry.size() == 1 && CountDamaged(dir) == 1 &&
                  DamagedContents(dir) == damaged,
              "a damaged # record falls back to the backup and keeps the nick");
        Check(ReadAll(dir / "identity_db.txt") == backup_text,
              "the backup restores the # nick record after a damaged record");
        Check(Claim(registry, owner, "#racer"),
              "the restored # nick remains owned after the damaged-file fallback");
    }

    {
        const fs::path dir = make_case("save-size-limit");
        const uint64_t limit = 64ull * 1024 * 1024;
        const std::string max_time = "9223372036854775807";
        auto make_nick = [](uint64_t value) {
            static const char kDigits[] = "2689";
            char nick[16];
            nick[0] = 'n';
            for (int pos = 14; pos >= 1; --pos) {
                nick[pos] = kDigits[value & 3];
                value >>= 2;
            }
            nick[15] = '\0';
            return std::string(nick);
        };
        auto line_for = [&](uint64_t index, const std::string& created, const std::string& seen,
                            bool pending, const std::string& until) {
            const std::string nick = make_nick(index);
            const std::string pub(64, 'a');
            const std::string recovery(64, 'b');
            const std::string pending_pub = pending ? std::string(64, 'c') : std::string();
            return nick + "\t" + nick + "\t" + pub + "\t" + created + "\t" + seen +
                   "\t" + recovery + "\t" + pending_pub + "\t" + until + "\n";
        };
        const std::string full_line = line_for(0, max_time, max_time, true, max_time);
        const std::string small_line = line_for(0, "1000000000", "1000000000", false, "0");
        std::string text = header;
        text.reserve(limit);
        uint64_t index = 0;
        while (text.size() + full_line.size() <= limit) {
            text += line_for(index++, max_time, max_time, true, max_time);
        }
        while (text.size() + small_line.size() <= limit) {
            text += line_for(index++, "1000000000", "1000000000", false, "0");
        }
        WriteAll(dir / "identity_db.txt", text);
        id::Registry registry;
        std::string error;
        Check(registry.Open(ConfigFor(dir), &error) && registry.size() == index,
              "a registry just under the file limit opens");
        std::string claimed;
        {
            TestLogCapture capture(root / "save-size-limit.log");
            Check(capture.good(), "capture the save size limit log");
            claimed = registry.Handle(ClaimRequest(owner, "zzzzzzzzzzzzzzz"), "127.0.0.1");
            const std::string log = capture.Finish();
            Check(log.find("database would exceed") != std::string::npos,
                  "Save refuses an oversized database with a log line");
        }
        Check(claimed.find("status=storage_error\n") != std::string::npos,
              "a claim that would push the database over the limit is refused");
        Check(fs::file_size(dir / "identity_db.txt") == text.size() &&
                  ReadAll(dir / "identity_db.txt") == text,
              "a refused oversized save leaves the database untouched");
    }

    fs::remove_all(root);
    std::printf("identity registry startup: %d check(s), %d failure(s)\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}

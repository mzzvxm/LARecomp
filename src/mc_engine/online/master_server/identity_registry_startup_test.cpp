// Host test of the master's nick registry start-up safety. The import of the
// text file of an older server: a missing, truncated, wrong-header or
// unparseable file never becomes a partial registry, falls back to a complete
// backup, and refuses to start when no complete copy exists. The database: a
// damaged or newer one, or a text file that changed after the import, refuses to
// start, and what was answered survives a stop that was not clean.
//
//   cmake --build <build dir> --target larecomp_identity_registry_startup_test
//   <build dir>/larecomp_identity_registry_startup_test
//

#include "identity_registry.h"
#include "../sqlite_store.h"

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

// The normalized nicks in a folder's database, in order, each followed by a space.
std::string Nicks(const fs::path& dir) {
    larecomp::online::SqliteDb db;
    larecomp::online::SqliteStatement s;
    std::string all;
    bool row = false;
    if (!fs::exists(dir / "identity.sqlite3") || !db.Open(dir / "identity.sqlite3", true) ||
        !db.Prepare(s, "SELECT norm FROM nicks ORDER BY norm;"))
        return "cannot read";
    while (s.Step(&row) && row) all += s.ColumnText(0) + " ";
    return all;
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
        Check(Nicks(dir) == "player " && !fs::exists(dir / "identity_db.txt"),
              "the claim is in the database, and no text file is made");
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
        Check(ReadAll(dir / "identity_db.txt.bak") == backup_text && !fs::exists(dir / "identity_db.txt"),
              "importing the backup changes no text file");
        Check(Claim(registry, newer, "newer") && Nicks(dir) == "newer player ",
              "a claim after the fallback keeps every backup record");
        id::Registry reopened;
        Check(reopened.Open(ConfigFor(dir), &error) && reopened.size() == 2, "...and starts again from the database");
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
        Check(ReadAll(dir / "identity_db.txt") == header + other_line + "broken line\n" &&
                  ReadAll(dir / "identity_db.txt.bak") == backup_text,
              "importing past a damaged primary changes neither text file");
        Check(Claim(registry, newer, "newer") && Nicks(dir) == "newer player ",
              "the backup records are kept and damaged records are not invented");
        id::Registry reopened;
        Check(reopened.Open(ConfigFor(dir), &error) && reopened.size() == 2,
              "the damaged text file it was imported beside does not stop the next start");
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
        Check(Claim(registry, newer, "newer") && Nicks(dir) == "newer player ",
              "a partial primary is never mixed with the backup records");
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
        Check(!fs::exists(dir / "identity.sqlite3"), "...and makes no database");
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
        Check(registry.Open(ConfigFor(dir), &error) && registry.size() == 1,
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
        Check(fs::is_directory(dir / "identity_db.txt") && !fs::exists(dir / "identity.sqlite3") &&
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
                  ReadAll(dir / "identity_db.txt") == primary_text && !fs::exists(dir / "identity.sqlite3"),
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
        Check(Nicks(dir) == "#racer ", "a nick starting with # is saved");
        id::Registry reopened;
        Check(reopened.Open(ConfigFor(dir), &error) && reopened.size() == 1,
              "a saved nick starting with # reloads instead of being dropped as a comment");
        Check(Claim(reopened, owner, "#racer") && Claim(reopened, newer, "Another"),
              "the # nick can claim and save again after reload");
        Check(Nicks(dir) == "#racer another ", "a later save keeps the nick starting with #");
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
                  !fs::exists(dir / "identity.sqlite3"),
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
        Check(registry.Open(ConfigFor(dir), &error) && registry.size() == 1 &&
                  ReadAll(dir / "identity_db.txt") == damaged,
              "a damaged # record falls back to the backup and keeps the nick");
        Check(Claim(registry, owner, "#racer"),
              "the restored # nick remains owned after the damaged-file fallback");
    }

    {
        const fs::path dir = make_case("largest-text-file");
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
        Check(Claim(registry, owner, "zzzzzzzzzzzzzzz") && registry.size() == index + 1,
              "a nick the text file had no room for is registered in the database");
        Check(ReadAll(dir / "identity_db.txt") == text, "the text file is left as it was");
    }

    {
        const fs::path dir = make_case("older-server-after-import");
        WriteAll(dir / "identity_db.txt", header + player_line);
        std::string error;
        {
            id::Registry registry;
            Check(registry.Open(ConfigFor(dir), &error) && Claim(registry, newer, "newer"), "import, then a new nick");
        }
        WriteAll(dir / "identity_db.txt", header + player_line + other_line);
        id::Registry registry;
        Check(!registry.Open(ConfigFor(dir), &error) && error.find("identity_db.txt") != std::string::npos &&
                  error.find("identity.sqlite3") != std::string::npos,
              "a text file that changed after the import refuses to start and names both files");
        Check(!Claim(registry, owner, "Player") && registry.size() == 0, "a registry that did not open answers no claim");
        fs::rename(dir / "identity_db.txt", dir / "aside.txt");
        Check(registry.Open(ConfigFor(dir), &error) && Nicks(dir) == "newer player ",
              "without the text file the database is kept");
        WriteAll(dir / "identity_db.txt", header + other_line);
        id::Registry after;
        Check(!after.Open(ConfigFor(dir), &error), "a text file that comes back different refuses to start");
    }

    {
        const fs::path dir = make_case("text-file-after-a-fresh-start");
        std::string error;
        {
            id::Registry registry;
            Check(registry.Open(ConfigFor(dir), &error), "a fresh start");
        }
        WriteAll(dir / "identity_db.txt", header + player_line);
        id::Registry registry;
        Check(!registry.Open(ConfigFor(dir), &error), "a text file that appears beside the database refuses to start");
    }

    {
        const fs::path dir = make_case("import-cut-short");
        WriteAll(dir / "identity_db.txt", header + player_line);
        WriteAll(dir / "identity.sqlite3.tmp", "half an import");
        WriteAll(dir / "identity.sqlite3.tmp-journal", "its journal");
        larecomp::online::SqliteTestFailNextWrite();
        id::Registry registry;
        std::string error;
        Check(!registry.Open(ConfigFor(dir), &error) && !fs::exists(dir / "identity.sqlite3") &&
                  !fs::exists(dir / "identity.sqlite3.tmp"),
              "an import that cannot be written refuses to start and leaves nothing behind");
        WriteAll(dir / "identity.sqlite3.tmp", "half an import");
        Check(registry.Open(ConfigFor(dir), &error) && Nicks(dir) == "player ", "the next start imports from the beginning");
    }

    {
        const fs::path dir = make_case("damaged-database");
        WriteAll(dir / "identity_db.txt", header + player_line);
        std::string error;
        {
            id::Registry registry;
            Check(registry.Open(ConfigFor(dir), &error), "import before the damage");
        }
        const std::string whole = ReadAll(dir / "identity.sqlite3");
        for (size_t page = 4096; page < whole.size(); page += 4096) {
            std::string one = whole;
            one.replace(page, 4096, std::string(4096, 'x'));
            WriteAll(dir / "identity.sqlite3", one);
            id::Registry registry;
            Check(!registry.Open(ConfigFor(dir), &error), "one damaged page refuses to start");
        }
        std::string bytes = whole;
        for (size_t at = 4096; at < bytes.size(); ++at) bytes[at] = 'x';
        WriteAll(dir / "identity.sqlite3", bytes);
        id::Registry registry;
        Check(!registry.Open(ConfigFor(dir), &error) && error.find("identity.sqlite3") != std::string::npos,
              "a damaged database refuses to start");
        Check(ReadAll(dir / "identity.sqlite3") == bytes, "...and is left as it was, not replaced by the old text file");
    }

    {
        const fs::path dir = make_case("newer-database");
        std::string error;
        {
            id::Registry registry;
            Check(registry.Open(ConfigFor(dir), &error), "a database to make newer");
        }
        {
            larecomp::online::SqliteDb db;
            Check(db.Open(dir / "identity.sqlite3", true) && db.Exec("UPDATE meta SET value = '2' WHERE key = 'schema_version';"),
                  "mark the database as a later version");
        }
        id::Registry registry;
        Check(!registry.Open(ConfigFor(dir), &error) && error.find("version") != std::string::npos,
              "a database of a later version refuses to start");
    }

    {
        // Stopped without a clean stop: every answered claim is already on disk.
        const fs::path dir = make_case("no-clean-stop"), copy = make_case("no-clean-stop-copy");
        id::Registry registry;
        std::string error;
        Check(registry.Open(ConfigFor(dir), &error) && Claim(registry, owner, "Player") && Claim(registry, other, "Other"),
              "two claims, and no clean stop");
        for (const char* name : {"identity.sqlite3", "identity.sqlite3-wal"})
            fs::copy_file(dir / name, copy / name, fs::copy_options::overwrite_existing);
        Check(Nicks(copy) == "other player ", "the files as a crash leaves them hold both nicks");
        Check(registry.SaveNow() && fs::file_size(dir / "identity.sqlite3-wal") == 0,
              "a clean stop folds the write-ahead log into the database");
    }

    {
        // The reserved names list: comments, blank lines, CRLF and a byte order mark are accepted;
        // a wrong line refuses the whole list and names its line.
        std::vector<id::ReservedName> names;
        std::string error;
        Check(id::ParseReservedNames(
                  "\xEF\xBB\xBF# team names\r\n\r\nQuartz\r\n  # indented note\r\nMascot\tABCDEF0123\r\n",
                  &names, &error) &&
                  names.size() == 2 && names[0].name == "Quartz" && names[0].fingerprint.empty() &&
                  names[1].name == "Mascot" && names[1].fingerprint == "abcdef0123",
              "the reserved names text accepts comments, CRLF, a BOM and an optional fingerprint");
        Check(!id::ParseReservedNames("Good\nBad\tXYZ\n", &names, &error) &&
                  error.find("line 2") != std::string::npos && error.find("fingerprint") != std::string::npos &&
                  names.empty(),
              "a bad fingerprint refuses the list with its line number and keeps no entries");
        Check(!id::ParseReservedNames("\xEF\xBB\xBFQuartz\nqu4rtz\n", &names, &error) &&
                  error.find("line 2") != std::string::npos && error.find("duplicate") != std::string::npos &&
                  error.find("line 1") != std::string::npos,
              "two reserved names equal after NormalizeNick refuse the list and name both lines");
        Check(!id::ParseReservedNames("---\n", &names, &error) && error.find("line 1") != std::string::npos &&
                  error.find("invalid name") != std::string::npos,
              "an invalid reserved name refuses the list with its line number");
        Check(!id::ParseReservedNames("Good\nToo\tMany\tFields\n", &names, &error) &&
                  error.find("line 2") != std::string::npos && error.find("tab") != std::string::npos,
              "too many tab-separated fields refuse the list with its line number");
        Check(!id::ParseReservedNames("Good\nNoKey\t\n", &names, &error) &&
                  error.find("line 2") != std::string::npos && error.find("missing fingerprint") != std::string::npos,
              "a tab with no fingerprint refuses the list with its line number");
    }

    fs::remove_all(root);
    std::printf("identity registry startup: %d check(s), %d failure(s)\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}

// Check that the game's identity code (identity_store.cpp, identity_client.cpp) behaves the same on top of the shared core
// (identity_core.cpp, identity_net.cpp) as it did before the split. The game's two files are compiled here WITHOUT the
// SDK, against small stand-ins for the SDK's profile and runtime, the settings and the log (test/stubs), and exercised
// through their public API on scratch folders, a fake relay and the real nick registry on 127.0.0.1.
//
// The same program is built against the code as it was before the split (a copy of the tree at 4364d9ca) and after it;
// both must pass every check, and both print what the code logged, so the two outputs can be compared line by line
// (identity_adapter_compare.ps1 does that). Nothing here knows how the code is organised inside: the key files are
// written and read by the check's own independent code (the file format, DPAPI, Argon2id for the backup).
//
//   identity_adapter_test <scenario>        scenario: fresh | existing | unreadable | legacy | legacyxuid | ops | client
//                                           and, for the code after the split only: setaside2 | importkeeps | locked (Windows)
//
// It needs LOCALAPPDATA (Windows) or XDG_DATA_HOME to point at a scratch folder: the scenarios set it themselves.

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "identity_test_support.h"
#include "../identity_client.h"
#include "../identity_store.h"
#if __has_include("../identity_core.h")
#include "../identity_core.h"
#include "../identity_net.h"
#include "../identity_notice.h"
#include "../../server_alias.h"
#include "../../friends/friends_list.h"
#endif
#include "../../protocol/identity_protocol.h"
#include "../../rate_my_ride/rmr_net.h"

#include <larecomp_log.h>
#include <rex/kernel/title_runtime.h>
#include <rex/xam/user_profile.h>
#include <settings/larecomp_settings.h>

#ifdef _WIN32
#include <windows.h>
#include <wincrypt.h>
#include <process.h>
#else
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>
#endif

// On Linux build with -DTEST_NO_HARD_LINKS -Wl,--wrap=link and run "saves" and "fresh".
#ifdef TEST_NO_HARD_LINKS
#include <cerrno>
extern "C" int __wrap_link(const char*, const char*) {
    errno = EOPNOTSUPP;
    return -1;
}
#endif

// Linux: build with -DTEST_NO_LOCKS -Wl,--wrap=flock and run "nolocks" and "copies".
#ifdef TEST_NO_LOCKS
#include <cerrno>
extern "C" int __wrap_flock(int, int) {
    errno = EOPNOTSUPP;
    return -1;
}
#endif

namespace fs = std::filesystem;
namespace idn = larecomp::identity;

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::printf("FAILED: %s\n", what.c_str());
    }
}
void CheckEq(const std::string& got, const std::string& want, const std::string& what) {
    ++g_checks;
    if (got != want) {
        ++g_failed;
        std::printf("FAILED: %s: got '%s', want '%s'\n", what.c_str(), got.c_str(), want.c_str());
    }
}

// ---- the check's own reading and writing of the files ------------------------------------------------------------

bool SealForCheck(const std::string& plain, std::string& out) {
#ifdef _WIN32
    DATA_BLOB in{DWORD(plain.size()), reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()))};
    DATA_BLOB sealed{};
    if (!CryptProtectData(&in, L"larecomp identity", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &sealed)) return false;
    out.assign(reinterpret_cast<const char*>(sealed.pbData), sealed.cbData);
    LocalFree(sealed.pbData);
    return true;
#else
    out = plain;
    return true;
#endif
}

bool UnsealForCheck(const std::string& sealed, std::string& out) {
#ifdef _WIN32
    DATA_BLOB in{DWORD(sealed.size()), reinterpret_cast<BYTE*>(const_cast<char*>(sealed.data()))};
    DATA_BLOB plain{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &plain)) return false;
    out.assign(reinterpret_cast<const char*>(plain.pbData), plain.cbData);
    LocalFree(plain.pbData);
    return true;
#else
    out = sealed;
    return true;
#endif
}

std::string Slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void Spit(const fs::path& p, const std::string& data) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary | std::ios::trunc) << data;
}

// What is in a key file, as plain "key=value" lines (empty when it cannot be read).
std::map<std::string, std::string> ReadKeyFile(const fs::path& p) {
    std::map<std::string, std::string> f;
    std::string sealed, plain;
    sealed = Slurp(p);
    if (sealed.empty() || !UnsealForCheck(sealed, plain)) return f;
    idn::ParseFields(plain, f);
    f["magic_ok"] = plain.rfind("LRIDSTORE1\n", 0) == 0 ? "1" : "0";
    return f;
}

void WriteKeyFile(const fs::path& p, const std::vector<std::pair<std::string, std::string>>& lines) {
    std::string plain = "LRIDSTORE1\n";
    for (const auto& [k, v] : lines) plain += k + "=" + v + "\n";
    std::string sealed;
    SealForCheck(plain, sealed);
    Spit(p, sealed);
}

std::string SeedHex(int base) {
    uint8_t s[32];
    for (int i = 0; i < 32; ++i) s[i] = uint8_t(base + i);
    return idn::ToHex(s, 32);
}

// The backup format, independently: "LRIDBAK1" salt(16) nonce(24) mac(16) body, Argon2id 64 MiB x3, XChaCha20-Poly1305.
bool OpenBackupForCheck(const std::string& file, const std::string& password, std::string& plain) {
    if (file.size() < 65 || file.compare(0, 8, "LRIDBAK1") != 0) return false;
    uint8_t salt[16], nonce[24], mac[16], key[32];
    std::memcpy(salt, file.data() + 8, 16);
    std::memcpy(nonce, file.data() + 24, 24);
    std::memcpy(mac, file.data() + 48, 16);
    std::vector<uint8_t> work(size_t(64 * 1024) * 1024);
    crypto_argon2_config config{CRYPTO_ARGON2_ID, 64 * 1024, 3, 1};
    crypto_argon2_inputs inputs{reinterpret_cast<const uint8_t*>(password.data()), salt, uint32_t(password.size()), 16};
    crypto_argon2(key, 32, work.data(), config, inputs, crypto_argon2_no_extras);
    const std::string cipher = file.substr(64);
    plain.assign(cipher.size(), '\0');
    const int rc = crypto_aead_unlock(reinterpret_cast<uint8_t*>(plain.data()), mac, key, nonce,
                                      reinterpret_cast<const uint8_t*>("LRIDBAK1"), 8,
                                      reinterpret_cast<const uint8_t*>(cipher.data()), cipher.size());
    crypto_wipe(key, 32);
    return rc == 0;
}

std::string FromHexText(const std::string& hex) {
    std::string out(hex.size() / 2, '\0');
    idn::FromHex(hex, reinterpret_cast<uint8_t*>(out.data()), out.size());
    return out;
}

// The golden backup (seed 00..1f, token a0..af, "correct horse battery staple"): see identity_commands_test.cpp.
const char* kGoldenBackup =
    "4c52494442414b31101112131415161718191a1b1c1d1e1f303132333435363738393a3b3c3d3e3f4041424344454647ca0a8c9d03060441"
    "65d0991af468f5646642cba168d01f24ea64b85c248f7b86d81ef999a90cfb566290143feeb5ea232ad8134957b8f105393426ec7c326ae4"
    "5c20e8f3a10643ab802c43ac6cb324e81fb57bcec5d90a2382398b751e023a77f9ffbf6398a4e1e612109dee517d18680671eae0a84a98c7"
    "27e4a7c3f415ad7f9f031c167be9";

// ---- the environment ----------------------------------------------------------------------------------------------

fs::path g_appdata;  // what LOCALAPPDATA / XDG_DATA_HOME points at
fs::path IdentityDir() { return g_appdata / "larecomp" / "identity"; }

void SetEnvironment(const fs::path& appdata) {
    g_appdata = appdata;
    fs::create_directories(appdata);
#ifdef _WIN32
    _putenv_s("LOCALAPPDATA", appdata.string().c_str());
#else
    setenv("XDG_DATA_HOME", appdata.string().c_str(), 1);
#endif
}

rex::xam::UserProfile* g_profile = nullptr;

void SetProfile(const std::string& name, uint64_t xuid) {
    g_profile = new rex::xam::UserProfile(name, xuid);
    rex::kernel::g_runtime.profile = g_profile;
}

std::string Hex16(uint64_t v) {
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llX", static_cast<unsigned long long>(v));
    return buf;
}

bool WaitFor(const std::function<bool()>& pred, int ms) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return pred();
}

// Whether the code has logged a line with this text (the worker's replies to recover and cancel are short-lived in the
// status: the next pass replaces them, so what it logged is what shows they happened).
bool LogHas(const std::string& text) {
    std::lock_guard<std::mutex> lk(idstub::LogMutex());
    for (const std::string& line : idstub::LogLines())
        if (line.find(text) != std::string::npos) return true;
    return false;
}

bool CodeShape(const std::string& code) {
    if (code.size() != 23) return false;
    for (size_t i = 0; i < code.size(); ++i) {
        if (i % 6 == 5) {
            if (code[i] != '-') return false;
        } else if (std::strchr("0123456789ABCDEFGHJKMNPQRSTVWXYZ", code[i]) == nullptr) {
            return false;
        }
    }
    return true;
}

// ---- scenarios --------------------------------------------------------------------------------------------------

constexpr uint64_t kXuid = 0xB13E0000000042ABull;

void Fresh(const fs::path&) {
    SetProfile("Tester", kXuid);
    Check(!idn::Loaded(), "not loaded before");
    idn::ApplyProfileIdentity();
    Check(idn::Loaded(), "loaded after");
    CheckEq(idn::Nick(), "Tester", "nick");
    const fs::path key = IdentityDir() / (Hex16(kXuid) + ".key");
    Check(fs::exists(key), "a key file named by the profile's XUID");
    const auto f = ReadKeyFile(key);
    Check(f.count("magic_ok") && f.at("magic_ok") == "1" && f.count("seed") && f.at("seed").size() == 64, "the key file holds LRIDSTORE1 and a 64 digit seed");
    uint8_t seed[32];
    Check(idn::FromHex(f.count("seed") ? f.at("seed") : "", seed, 32), "the seed is hex");
    const idn::KeyPair kp = idn::KeyPairFromSeed(seed);
    CheckEq(idn::KeyFingerprint(), idn::Fingerprint(kp.pub), "the fingerprint is the key's");
    CheckEq(Hex16(idn::Xuid()), Hex16(idn::XuidFromPublicKey(kp.pub)), "the XUID is the key's");
    CheckEq(Hex16(g_profile->GetXUID()), Hex16(idn::Xuid()), "the guest's XUID was set from the identity");
    Check(!idn::RmrToken().has_value(), "no Rate My Ride token yet");
    CheckEq(idn::PendingRecoveryCode(), "", "no recovery code yet");
    Check(!idn::RestartNeeded(), "no restart needed");
    Check(std::memcmp(idn::Keys().pub, kp.pub, 32) == 0, "Keys() are the seed's");
    idn::ApplyProfileIdentity();  // once
    Check(idn::Loaded(), "a second call changes nothing");
    Check(!fs::exists(IdentityDir() / (Hex16(kXuid) + ".key.tmp")), "no temp file is left");
}

void Existing(const fs::path&) {
    SetProfile("Tester", kXuid);
    WriteKeyFile(IdentityDir() / (Hex16(kXuid) + ".key"),
                 {{"seed", SeedHex(1)}, {"rmr", "a0a1a2a3a4a5a6a7a8a9aaabacadaeaf"}, {"code", "ABCDE-FGHJK-MNPQR-STVWX"}, {"code_remind", "777"}});
    idn::ApplyProfileIdentity();
    uint8_t seed[32];
    idn::FromHex(SeedHex(1), seed, 32);
    const idn::KeyPair kp = idn::KeyPairFromSeed(seed);
    CheckEq(idn::KeyFingerprint(), idn::Fingerprint(kp.pub), "an existing key is the one used");
    CheckEq(Hex16(idn::Xuid()), Hex16(idn::XuidFromPublicKey(kp.pub)), "its XUID");
    Check(idn::RmrToken().has_value() && (*idn::RmrToken())[0] == 0xA0 && (*idn::RmrToken())[15] == 0xAF, "its Rate My Ride token");
    CheckEq(idn::PendingRecoveryCode(), "ABCDE-FGHJK-MNPQR-STVWX", "its waiting code");
    CheckEq(std::to_string(idn::RecoveryCodeRemindAfter()), "777", "its reminder");
    Check(fs::exists(IdentityDir() / (Hex16(kXuid) + ".key")) && !fs::exists(IdentityDir() / (Hex16(kXuid) + ".key.unreadable")), "the file is left as it was");
}

void Unreadable(const fs::path&) {
    SetProfile("Tester", kXuid);
    Spit(IdentityDir() / (Hex16(kXuid) + ".key"), "this is not a key file at all");
    idn::ApplyProfileIdentity();
    Check(idn::Loaded(), "a new identity is made");
    Check(fs::exists(IdentityDir() / (Hex16(kXuid) + ".key.unreadable")), "the file that cannot be read is kept aside");
    CheckEq(Slurp(IdentityDir() / (Hex16(kXuid) + ".key.unreadable")), "this is not a key file at all", "...untouched");
    const auto f = ReadKeyFile(IdentityDir() / (Hex16(kXuid) + ".key"));
    Check(f.count("magic_ok") && f.at("magic_ok") == "1", "and a readable key stands where it was");
}

void Legacy(const fs::path&) {
    // The SDK has a per-profile XUID now; the key an older SDK filed by the gamertag becomes this profile's.
    SetProfile("Tester", kXuid);
    WriteKeyFile(IdentityDir() / "name_Tester.key", {{"seed", SeedHex(7)}});
    Spit(IdentityDir() / "name_Tester.tickets", "00=11\n");
    idn::ApplyProfileIdentity();
    uint8_t seed[32];
    idn::FromHex(SeedHex(7), seed, 32);
    CheckEq(idn::KeyFingerprint(), idn::Fingerprint(idn::KeyPairFromSeed(seed).pub), "the key filed by name is the profile's key");
    Check(!fs::exists(IdentityDir() / "name_Tester.key") && fs::exists(IdentityDir() / (Hex16(kXuid) + ".key")), "it moved to the profile's id");
    Check(!fs::exists(IdentityDir() / "name_Tester.tickets") && fs::exists(IdentityDir() / (Hex16(kXuid) + ".tickets")), "and its tickets with it");
}

void LegacyXuid(const fs::path&) {
    // A profile that still has the shared XUID is filed by name.
    SetProfile("Tester", 0xB13EBABEBABEBABEull);
    idn::ApplyProfileIdentity();
    Check(fs::exists(IdentityDir() / "name_Tester.key"), "a profile with the legacy XUID gets name_<gamertag>.key");
}

void Ops(const fs::path& tmp) {
    SetProfile("Tester", kXuid);
    idn::ApplyProfileIdentity();
    const fs::path key = IdentityDir() / (Hex16(kXuid) + ".key");
    const std::string seed_hex = ReadKeyFile(key)["seed"];

    // Rate My Ride token.
    std::array<uint8_t, 16> tok;
    for (size_t i = 0; i < 16; ++i) tok[i] = uint8_t(0x40 + i);
    idn::SetRmrToken(tok);
    Check(idn::RmrToken().has_value() && *idn::RmrToken() == tok, "the token is kept in memory");
    auto f = ReadKeyFile(key);
    CheckEq(f["rmr"], "404142434445464748494a4b4c4d4e4f", "and in the file");
    CheckEq(f["seed"], seed_hex, "the seed in the file is unchanged");

    // Recovery code, reminder, acknowledge.
    idn::SetPendingRecoveryCode("ABCDE-FGHJK-MNPQR-STVWX");
    CheckEq(idn::PendingRecoveryCode(), "ABCDE-FGHJK-MNPQR-STVWX", "the code is kept");
    f = ReadKeyFile(key);
    CheckEq(f["code"], "ABCDE-FGHJK-MNPQR-STVWX", "in the file");
    Check(!f.count("code_remind"), "no reminder line while it is 0");
    idn::SetRecoveryCodeRemindAfter(idn::kNeverRemind);
    CheckEq(std::to_string(idn::RecoveryCodeRemindAfter()), "-1", "never remind");
    f = ReadKeyFile(key);
    CheckEq(f["code_remind"], "-1", "in the file");
    CheckEq(f["rmr"], "404142434445464748494a4b4c4d4e4f", "the token survives");
    idn::SetPendingRecoveryCode("BCDEF-GHJKM-NPQRS-TVWXY");
    CheckEq(std::to_string(idn::RecoveryCodeRemindAfter()), "0", "a new code resets the reminder");
    idn::AcknowledgeRecoveryCode();
    CheckEq(idn::PendingRecoveryCode(), "", "acknowledged");
    f = ReadKeyFile(key);
    Check(!f.count("code") && !f.count("code_remind"), "the file has no code any more");
    idn::SetRecoveryCodeRemindAfter(5);
    CheckEq(std::to_string(idn::RecoveryCodeRemindAfter()), "0", "no reminder is set when no code waits");
    CheckEq(f["seed"], seed_hex, "the seed is unchanged");

    // The invitation to link the name has its own date, with or without a code.
    idn::SetSiteLinkRemindAfter(1234);
    CheckEq(std::to_string(idn::SiteLinkRemindAfter()), "1234", "the invitation is put off");
    CheckEq(ReadKeyFile(key)["site_remind"], "1234", "in the file");
    idn::SetPendingRecoveryCode("ABCDE-FGHJK-MNPQR-STVWX");
    idn::AcknowledgeRecoveryCode();
    CheckEq(ReadKeyFile(key)["site_remind"], "1234", "a recovery code does not touch it");
    idn::SetSiteLinkRemindAfter(idn::kNeverRemind);
    CheckEq(ReadKeyFile(key)["site_remind"], "-1", "never");
    idn::SetSiteLinkRemindAfter(0);
    Check(!ReadKeyFile(key).count("site_remind"), "no line while it is 0");
    Check(!idn::SiteAsked() && !ReadKeyFile(key).count("site_asked"), "no code asked for");
    idn::SetSiteAsked(true);
    CheckEq(ReadKeyFile(key)["site_asked"], "1", "a code asked for is remembered");
    idn::SetSiteAsked(false);
    Check(!ReadKeyFile(key).count("site_asked"), "until it is settled");

    // Tickets.
    uint8_t master[32];
    for (int i = 0; i < 32; ++i) master[i] = uint8_t(200 + i);
    idn::Ticket t{};
    t.body.version = 1;
    t.body.nick_len = 6;
    std::memcpy(t.body.nick, "Tester", 6);
    std::memcpy(t.body.pubkey, idn::Keys().pub, 32);
    t.body.expires = 4102444800ull;
    idn::Ticket got{};
    Check(!idn::CachedTicket(master, got), "no ticket yet");
    idn::StoreTicket(master, t);
    Check(idn::CachedTicket(master, got) && std::memcmp(&got, &t, sizeof(t)) == 0, "a stored ticket comes back");
    const std::string tickets = Slurp(IdentityDir() / (Hex16(kXuid) + ".tickets"));
    Check(tickets.rfind(idn::ToHex(master, 32) + "=", 0) == 0 && tickets.back() == '\n', "the ticket file is '<master key hex>=<ticket hex>' lines");
    idn::Ticket other = t;
    other.body.pubkey[0] ^= 1;
    uint8_t master2[32] = {1};
    idn::StoreTicket(master2, other);
    Check(!idn::CachedTicket(master2, got), "a ticket for another key is not this key's");

    // Backup: export, read with the check's own code; import the golden file made before the split.
    const fs::path out = tmp / "ops-out";
    fs::create_directories(out);
    std::string err;
    Check(!idn::ExportBackup(out / "short.lrid", "short", &err) && err == "use a password of at least 8 characters", "a short password: the game's sentence");
    Check(idn::ExportBackup(out / "a.lrid", "correct horse battery staple", &err), "export works");
    std::string plain;
    Check(OpenBackupForCheck(Slurp(out / "a.lrid"), "correct horse battery staple", plain), "the exported file opens with the format as specified");
    Check(plain.find("seed=" + seed_hex) != std::string::npos && plain.find("rmr=404142434445464748494a4b4c4d4e4f") != std::string::npos && plain.find("code") == std::string::npos,
          "it holds the seed and the token and no code");
    CheckEq(plain, "LRIDSTORE1\nseed=" + seed_hex + "\nrmr=404142434445464748494a4b4c4d4e4f\n", "the exact text inside");
    Check(!idn::ImportBackup(out / "a.lrid", "wrong password!", &err) && err == "wrong password, or the file is damaged", "wrong password: the game's sentence");
    Check(!idn::ImportBackup(out / "none.lrid", "correct horse battery staple", &err) && err.rfind("cannot read ", 0) == 0, "a file that is not there");
    Spit(out / "junk.lrid", std::string(100, 'x'));
    Check(!idn::ImportBackup(out / "junk.lrid", "correct horse battery staple", &err) && err == "not a LARecomp identity backup", "not a backup");
    Check(!idn::RestartNeeded(), "failed imports need no restart");

    Spit(out / "golden.lrid", FromHexText(kGoldenBackup));
    Check(idn::ImportBackup(out / "golden.lrid", "correct horse battery staple", &err), "import of the file made before the split");
    Check(idn::RestartNeeded(), "the game must restart to use it");
    f = ReadKeyFile(key);
    CheckEq(f["seed"], "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", "the key file now holds the backup's seed");
    CheckEq(f["rmr"], "a0a1a2a3a4a5a6a7a8a9aaabacadaeaf", "and token");
    Check(!f.count("code"), "no code");
    Check(!fs::exists(IdentityDir() / (Hex16(kXuid) + ".tickets")), "the tickets of the old key are gone");
    // This session keeps the old XUID (the guest has it).
    CheckEq(idn::KeyFingerprint(), idn::Fingerprint(idn::Keys().pub), "the running identity is unchanged until the restart");
    CheckEq(Hex16(idn::Xuid()), Hex16(g_profile->GetXUID()), "...and so is the guest's XUID");
    Check(std::string(idn::DefaultBackupPath().filename().string()) == "LARecomp identity - Tester.lrid", "the default backup name");
}

// ---- what the online review changed: scenarios for the code after the split only --------------------------------------
//
// The code before the split had none of these rules, so identity_adapter_compare.ps1 runs them on the "after" build alone (it
// takes their exit status as the verdict). The scenarios above stay the same program on both sides.

// The key files the game kept beside a key it replaced: "<id>.key.replaced-<time>".
std::vector<fs::path> ReplacedCopies() {
    std::vector<fs::path> found;
    const std::string prefix = Hex16(kXuid) + ".key.replaced-";
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(IdentityDir(), ec))
        if (e.path().filename().string().rfind(prefix, 0) == 0) found.push_back(e.path());
    return found;
}

// A file that cannot be read is set aside under a free name: an earlier set-aside file is the first copy, and may be the only one.
void SetAsideTwice(const fs::path&) {
    SetProfile("Tester", kXuid);
    const fs::path key = IdentityDir() / (Hex16(kXuid) + ".key");
    Spit(key.string() + ".unreadable", "the first file that was set aside");
    Spit(key, "the second file that cannot be read");
    idn::ApplyProfileIdentity();
    Check(idn::Loaded(), "a new identity is made");
    CheckEq(Slurp(key.string() + ".unreadable"), "the first file that was set aside", "the earlier set-aside file is untouched");
    CheckEq(Slurp(key.string() + ".unreadable-2"), "the second file that cannot be read", "the new one is kept under the next name");
    const auto f = ReadKeyFile(key);
    Check(f.count("magic_ok") && f.at("magic_ok") == "1", "and a readable key stands where it was");
}

// An import of another key keeps the key it replaces beside the new one, byte for byte.
void ImportKeepsOldKey(const fs::path& tmp) {
    SetProfile("Tester", kXuid);
    idn::ApplyProfileIdentity();
    const fs::path key = IdentityDir() / (Hex16(kXuid) + ".key");
    const std::string before = Slurp(key);
    Check(ReplacedCopies().empty(), "no copy before");
    const fs::path out = tmp / "import-out";
    Spit(out / "golden.lrid", FromHexText(kGoldenBackup));
    std::string err;
    Check(idn::ImportBackup(out / "golden.lrid", "correct horse battery staple", &err), "the import works (" + err + ")");
    const auto copies = ReplacedCopies();
    Check(copies.size() == 1, "one copy of the replaced key is kept");
    if (!copies.empty()) CheckEq(Slurp(copies[0]), before, "it is the file that was replaced, byte for byte");
    CheckEq(ReadKeyFile(key)["seed"], "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", "and the key file holds the backup's seed");
    Check(!fs::exists(IdentityDir() / (Hex16(kXuid) + ".key.tmp")), "no temp file is left");
}

#ifdef _WIN32
// A good key file that another program holds open exclusively (a scan, a backup tool, a second game on the same profile) at the moment
// the game starts: the key is not a missing file, so no new key is made and saved over it, and nothing is moved aside.
void KeyHeldOpen(const fs::path&) {
    SetProfile("Tester", kXuid);
    const fs::path key = IdentityDir() / (Hex16(kXuid) + ".key");
    WriteKeyFile(key, {{"seed", SeedHex(1)}, {"rmr", "a0a1a2a3a4a5a6a7a8a9aaabacadaeaf"}});
    const std::string before = Slurp(key);
    HANDLE hold = CreateFileW(key.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(hold != INVALID_HANDLE_VALUE, "the key file is held open, no sharing");
    idn::ApplyProfileIdentity();
    if (hold != INVALID_HANDLE_VALUE) CloseHandle(hold);
    Check(idn::Loaded(), "the session runs on an identity");
#if __has_include("../identity_core.h")
    Check(!idn::KeyStored(), "a busy file means a temporary key");
#endif
    idn::SetPendingRecoveryCode("ABCDE-FGHJK-MNPQR-STVWX");  // a change that would be saved
    CheckEq(Slurp(key), before, "the key file is the same bytes: nothing was written over it");
    Check(!fs::exists(key.string() + ".unreadable"), "and it was not moved aside");
#if __has_include("../identity_core.h")
    hold = CreateFileW(key.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(hold != INVALID_HANDLE_VALUE && LockFile(hold, 1, 0, 1, 0), "deny a byte after a successful open");
    idn::core::KeyRecord rec;
    Check(idn::core::LoadKey(IdentityDir(), Hex16(kXuid), rec) == idn::core::Load::kBusy,
          "a read error does not make the key unreadable");
    if (hold != INVALID_HANDLE_VALUE) CloseHandle(hold);
    Check(idn::core::LoadKey(IdentityDir(), Hex16(kXuid), rec) == idn::core::Load::kLoaded, "retry after unlocking");
#endif
    Check(!fs::exists(IdentityDir() / (Hex16(kXuid) + ".key.tmp")), "no temp file is left");
}

// A file that cannot be read and cannot be moved (held open without the right to delete): the file is left alone, the session runs on
// an identity it does not save, and a later import keeps the file's bytes before it writes the new key.
void UnreadableAndLocked(const fs::path& tmp) {
    SetProfile("Tester", kXuid);
    const fs::path key = IdentityDir() / (Hex16(kXuid) + ".key");
    const std::string junk = "unreadable, and held open by something else";
    Spit(key, junk);
    HANDLE hold = CreateFileW(key.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(hold != INVALID_HANDLE_VALUE, "the file is held open for reading only");
    idn::ApplyProfileIdentity();
    Check(idn::Loaded(), "the session runs on a new identity");
    Check(!fs::exists(key.string() + ".unreadable"), "the file could not be moved, and was not");
    idn::SetPendingRecoveryCode("ABCDE-FGHJK-MNPQR-STVWX");  // a change that would be saved
    if (hold != INVALID_HANDLE_VALUE) CloseHandle(hold);
    CheckEq(Slurp(key), junk, "nothing was written over the file, not at the start and not by a later change");
    Check(!fs::exists(IdentityDir() / (Hex16(kXuid) + ".key.tmp")), "no temp file is left");
    const fs::path out = tmp / "locked-out";
    Spit(out / "golden.lrid", FromHexText(kGoldenBackup));
    std::string err;
    Check(idn::ImportBackup(out / "golden.lrid", "correct horse battery staple", &err), "an import is allowed (" + err + ")");
    const auto copies = ReplacedCopies();
    Check(copies.size() == 1, "the unreadable file is kept before the new key is written");
    if (!copies.empty()) CheckEq(Slurp(copies[0]), junk, "...byte for byte");
    CheckEq(ReadKeyFile(key)["seed"], "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", "and the key file holds the backup's seed");
}
#endif

// A request to the master by hand (the check's rival player), independent of the code under test.
std::string RivalCall(uint16_t port, const std::string& op, const std::string& nick, const idn::KeyPair& kp, const std::string& code) {
    const std::string pub = idn::ToHex(kp.pub, 32);
    const int64_t now = idn::NowUnix();
    const std::string salt = idn::NewSalt();
    uint8_t sig[64];
    idn::Sign(sig, kp, idn::RequestMessage(op, nick, pub, now, salt, op == "recover" ? idn::CanonicalCode(code) : ""));
    std::string body = "op=" + op + "\nnick=" + nick + "\npubkey=" + pub + "\ntime=" + std::to_string(now) + "\nsalt=" + salt + "\nsig=" + idn::ToHex(sig, 64) + "\n";
    if (op == "recover") body += "code=" + code + "\n";
    const auto r = rmr::net::Post("127.0.0.1", port, idn::kMasterPath, std::vector<uint8_t>(body.begin(), body.end()), 2000, 4000);
    return std::string(r.body.begin(), r.body.end());
}

#if __has_include("../identity_core.h")
void ProfileLock(const std::string& scenario) {
    SetProfile("Tester", kXuid);
    const fs::path key = IdentityDir() / (Hex16(kXuid) + ".key");
    const fs::path path = IdentityDir() / (Hex16(kXuid) + ".key.lock");
    fs::create_directories(IdentityDir());
    const bool first = scenario == "firstheld";
    if (!first) WriteKeyFile(key, {{"seed", SeedHex(1)}});
    const auto before = Slurp(key);
    const bool held = first || scenario == "held";
    if (scenario == "nolockfile") fs::create_directory(path);
#ifdef _WIN32
    HANDLE file = INVALID_HANDLE_VALUE;
    if (held) {
        file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        Check(file != INVALID_HANDLE_VALUE && LockFile(file, 0, 0, 1, 0), "hold the profile lock");
    }
    auto release = [&] { if (file != INVALID_HANDLE_VALUE) CloseHandle(file); file = INVALID_HANDLE_VALUE; };
#else
    int file = -1;
    if (held) {
        file = ::open(path.c_str(), O_RDWR | O_CREAT, 0600);
        Check(file >= 0 && ::flock(file, LOCK_EX | LOCK_NB) == 0, "hold the profile lock");
    }
    auto release = [&] { if (file >= 0) ::close(file); file = -1; };
#endif
    auto bounded = [&](auto action) {
        auto task = std::async(std::launch::async, action);
        const bool ready = task.wait_for(std::chrono::seconds(3)) == std::future_status::ready;
        Check(ready, "the operation returns within three seconds");
        if (!ready) release();
        task.get();
    };
    bounded([] { idn::ApplyProfileIdentity(); });
    if (first) {
        Check(idn::Loaded() && !idn::KeyStored() && !fs::exists(key), "first launch waits for a later session to create a key");
        release();
        return;
    }
    uint8_t seed[32]{};
    idn::FromHex(SeedHex(1), seed, 32);
    Check(idn::KeyStored() && idn::KeyFingerprint() == idn::Fingerprint(idn::KeyPairFromSeed(seed).pub), "the existing key is in use");
    const std::string code = "ABCDE-FGHJK-MNPQR-STVWX";
    auto save = [&] { idn::SetPendingRecoveryCode(code); };
    bounded(save);
    if (held || scenario == "nolockfile") {
        Check(Slurp(key) == before && !idn::RestartNeeded(), "the save was refused this time");
        Check(idn::Unsaved() && idn::PendingRecoveryCode() == code, "the code is kept and known to be unsaved");
        const auto start = std::chrono::steady_clock::now();
        idn::SaveUnsaved();
        Check(std::chrono::steady_clock::now() - start < std::chrono::seconds(1), "another try does not wait for the lock");
        Check(idn::Unsaved() && Slurp(key) == before, "the change stays unsaved while the file is locked");
        release();
        if (!held) fs::remove(path);
        idn::SaveUnsaved();
    }
    Check(!idn::Unsaved(), "nothing is left unsaved");
    const auto fields = ReadKeyFile(key);
    Check(fields.at("seed") == SeedHex(1) && fields.count("code") && fields.at("code") == code, "the same key saves");
}

void TwoCopies(const fs::path& tmp, const char* exe) {
    SetProfile("Tester", kXuid);
    idn::ApplyProfileIdentity();
    idn::SetPendingRecoveryCode("ABCDE-FGHJK-MNPQR-STVWX");
    const fs::path key = IdentityDir() / (Hex16(kXuid) + ".key");
    const auto before = Slurp(key);
    const std::string password = "correct horse battery staple";
    Check(idn::ExportBackup(tmp / "original.lrid", password, nullptr), "save the running game's key");
    Spit(tmp / "golden.lrid", FromHexText(kGoldenBackup));
#ifdef _WIN32
    const std::string folder = "\"" + tmp.string() + "\"";
    Check(_spawnl(_P_WAIT, exe, exe, "importchild", folder.c_str(), nullptr) == 0, "the other game imports");
#else
    const pid_t child = fork();
    if (child == 0) {
        execlp(exe, exe, "importchild", tmp.c_str(), nullptr);
        _exit(127);
    }
    int status = 0;
    Check(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "the other game imports");
#endif
    const auto imported = Slurp(key);
    Check(imported != before && !idn::RestartNeeded(), "the other game changed the key");
    idn::AcknowledgeRecoveryCode();
    Check(idn::RestartNeeded() && !idn::KeyStored(), "the running game needs a restart");
    Check(Slurp(key) == imported, "the other game's import survives acknowledgement");
    Check(idn::ImportBackup(tmp / "original.lrid", password, nullptr), "import the running game's original key");
    bool kept = false;
    for (const auto& copy : ReplacedCopies())
        if (Slurp(copy) == imported) kept = true;
    Check(kept, "the second import kept the key on disk at the time");
}

void Saves(const fs::path& tmp) {
    namespace core = idn::core;
    const fs::path dir = IdentityDir();
    const std::string id = Hex16(kXuid);
    const fs::path key = core::KeyPath(dir, id);
    const fs::path other = dir / (id + ".key.tmp");
    Spit(other, "another writer");
    core::KeyRecord first{}, second{};
    first.seed[0] = 1;
    second.seed[0] = 2;
    auto create = [&](const core::KeyRecord& rec) {
        return core::SaveKey(dir, id, rec, core::SaveMode::kCreate);
    };
    Check(create(first), "create the first key");
    const std::string original = Slurp(key);
    Check(!create(second) && Slurp(key) == original, "a late first save leaves the first key whole");
    CheckEq(Slurp(other), "another writer", "a separate temporary file is left alone");
    fs::remove(key);
    bool a = false, b = false;
    std::thread writer([&] { a = create(first); });
    b = create(second);
    writer.join();
    core::KeyRecord winner{};
    Check(a != b && core::LoadKey(dir, id, winner) == core::Load::kLoaded && winner.SameKeyAs(a ? first : second),
          "two launches publish one complete key");
    Check(!core::WriteFileAtomic(dir, "data") && fs::is_directory(dir), "a directory cannot be replaced");
    Spit(other, "another writer");
    Check(!core::WriteFileAtomic(other / "file", "data"), "a file cannot hold a temporary file");

    SetProfile("Tester", kXuid);
    idn::ApplyProfileIdentity();
    idn::SetPendingRecoveryCode("ABCDE-FGHJK-MNPQR-STVWX");
    const fs::path backup = tmp / "golden.lrid";
    Spit(backup, FromHexText(kGoldenBackup));
    std::string err;
#ifdef _WIN32
    const fs::path root = tmp / "friends";
    idn::SetUserDataRoot(root);
    core::KeyRecord restored;
    const std::string password = "correct horse battery staple";
    Check(core::OpenBackup(Slurp(backup), password, restored) == core::BackupResult::kOk, "read the backup");
    const fs::path pending = root / (larecomp::friends::ListFileName(restored.Fingerprint()) + ".restore");
    Spit(pending, "waiting");
    std::string sealed;
    Check(core::SealBytes(password, "new list", sealed), "seal the friend list");
    Spit(backup.string() + ".friends", sealed);
    const std::string before = Slurp(key);
    HANDLE hold = CreateFileW(key.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(hold != INVALID_HANDLE_VALUE, "hold the destination open for reading");
    Check(!idn::ImportBackup(backup, "correct horse battery staple", &err) && err.starts_with("cannot save"),
          "an import reports a failed replace");
    CheckEq(Slurp(pending), "waiting", "a failed key import leaves the pending restore alone");
    Check(!idn::RestartNeeded() && Slurp(key) == before, "a failed import leaves the current key active and whole");
    if (hold != INVALID_HANDLE_VALUE) CloseHandle(hold);
    idn::SetRecoveryCodeRemindAfter(1234);
    Check(Slurp(key) != before, "the current key can still be saved");
    hold = CreateFileW(pending.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(hold != INVALID_HANDLE_VALUE, "hold the pending restore open");
    Check(idn::ImportBackup(backup, password, &err) && idn::RestartNeeded() && err.find("friend list") != std::string::npos,
          "the key succeeds with a visible warning when the list fails");
    CheckEq(Slurp(pending), "waiting", "a failed list replacement preserves the pending restore");
    if (hold != INVALID_HANDLE_VALUE) CloseHandle(hold);
#endif
    Check(idn::ImportBackup(backup, "correct horse battery staple", &err), "an import succeeds after release");
#ifdef _WIN32
    Check(err.empty() && Slurp(pending) == "new list", "a retry publishes the list and clears the warning");
#endif
    const std::string imported = Slurp(key);
    idn::AcknowledgeRecoveryCode();
    Check(Slurp(key) == imported, "acknowledging the old code leaves the import alone");
    idn::SetPendingRecoveryCode("ABCDE-FGHJK-MNPQR-STVWX");
    idn::SetRecoveryCodeRemindAfter(5678);
    idn::SetRmrToken({});
    Check(Slurp(key) == imported, "later reminders, codes and tokens leave the import alone");
    for (const auto& entry : fs::directory_iterator(dir))
        Check(entry.path() == other || entry.path().extension() != ".tmp", "no private temporary file remains");
}
#endif

void Temporary(const fs::path& tmp) {
    SetProfile("Tester", kXuid);
    Spit(IdentityDir(), "no room for a key directory");
    idn::ApplyProfileIdentity();
    Check(idn::Loaded() && idn::Xuid() != 0, "play continues after a failed first save");
    fs::remove(IdentityDir());

    idtest::StartSockets();
    idtest::FakeMaster master;
    Check(master.Start(tmp / "master", 2), "the master starts");
    idtest::FakeRelay relay;
    relay.Configure(master.public_key(), master.port(), true);
    relay.Start();
    larecomp::cvar::SetFlagByName("mcla_online_server", relay.Address());
    larecomp::cvar::SetFlagByName("mcla_online_enable", "true");
    idn::StartClient();
    Check(WaitFor([] { return idn::GetStatus().generation >= 2; }, 5000), "the first check finishes");
    const auto generation = idn::GetStatus().generation;
    idn::RequestRecover("ABCDE-FGHJK-MNPQR-STVWX");
    idn::RequestCancelTransfer();
    idn::CheckNow();
    Check(WaitFor([&] {
        const auto status = idn::GetStatus();
        return status.generation >= generation + 2 && status.check != idn::Check::kWorking && relay.hellos() >= 2;
    }, 5000), "the second check finishes");
    Check(relay.hellos() >= 2, "the relay is still contacted");
    Check(master.posts() == 0, "no claim, recovery or cancellation with a temporary key");
    Check(!fs::exists(IdentityDir() / (Hex16(kXuid) + ".key")), "a later change cannot publish the temporary key");
}

// A PC with a wrong clock still registers its nick, recovers and cancels: the request the nick server refuses as
// bad_clock is signed once more with the server's time. clock_offset_sec is how wrong this PC's clock is.
void WrongClock(const fs::path& tmp) {
    idtest::StartSockets();
    idtest::FakeMaster master;
    Check(master.Start(tmp / "master", 2), "the master starts");
    idtest::FakeRelay relay;
    relay.Configure(master.public_key(), master.port(), true);
    relay.Start();

    struct Hooks final : idn::net::TicketHooks {
        idn::Ticket ticket{};
        bool have = false;
        std::string notes;
        bool Cached(const uint8_t (&)[32], idn::Ticket& out) override {
            out = ticket;
            return have;
        }
        void Put(const uint8_t (&)[32], const idn::Ticket& t) override {
            ticket = t;
            have = true;
        }
        void SetRecoveryCode(const std::string&) override {}
        void Note(const std::string& line) override { notes += line + "\n"; }
    };

    uint8_t seed[32];
    for (int i = 0; i < 32; ++i) seed[i] = uint8_t(40 + i);
    const idn::KeyPair keys = idn::KeyPairFromSeed(seed);
    Hooks hooks;
    idn::net::CycleInput in;
    in.host = "127.0.0.1";
    in.port = relay.port();
    in.nick = "Clock";
    in.keys = &keys;
    // The loopback master is an official name server, or is not.
    namespace alias = larecomp::server_alias;
    const auto official = [](bool on) {
        if (on)
            alias::SetPairForTests("official.invalid", "127.0.0.1");
        else
            alias::SetPairForTests(alias::kName, alias::kBuiltInAddress);
    };
    // One game whose clock is changed under it: nothing learned from the last answer may be used for the next one.
    const int64_t minutes = 179 * 60;
    official(true);
    for (const int64_t off : {minutes, -minutes, int64_t(0), 2 * 24 * 3600 + minutes, -minutes}) {
        hooks.have = false;
        hooks.notes.clear();
        in.options.clock_offset_sec = off;
        const int posts = master.posts();
        idn::Status s;
        idn::net::Cycle(s, in, hooks, nullptr);
        const std::string what = "clock off by " + std::to_string(off) + " s: ";
        Check(s.check == idn::Check::kVerified, (what + "verified (" + s.detail + ")").c_str());
        CheckEq(s.master_status, "ok", (what + "the master's last answer is ok").c_str());
        Check(relay.Admitted("Clock") && hooks.have, (what + "admitted, ticket kept").c_str());
        CheckEq(std::to_string(master.posts() - posts), off ? "2" : "1", (what + "one retry, only when refused").c_str());
        Check((hooks.notes.find("min off") != std::string::npos) == (off != 0), (what + "the log says so").c_str());
    }

    // A name server that is not official: an earlier time is taken from it, a later one is not.
    official(false);
    for (const int64_t off : {minutes, -minutes}) {
        hooks.have = false;
        in.options.clock_offset_sec = off;
        const int posts = master.posts();
        idn::Status s;
        idn::net::Cycle(s, in, hooks, nullptr);
        const bool ahead = off > 0;
        const std::string what = std::string("another name server, clock ") + (ahead ? "ahead: " : "behind: ");
        Check(s.check == (ahead ? idn::Check::kVerified : idn::Check::kFailed), (what + s.detail).c_str());
        CheckEq(s.master_status, ahead ? "ok" : "bad_clock", (what + "the master's last answer").c_str());
        CheckEq(std::to_string(master.posts() - posts), ahead ? "2" : "1", (what + "asked").c_str());
        std::string lines;
        for (const char* line : idn::NameNoticeLines(s.check, s.master_status, true)) lines += line;
        Check(ahead ? lines.empty() : lines.find("Set the clock of this PC") != std::string::npos,
              (what + "the screen says what to do").c_str());
    }
    // The second official name, which the relay's own address can be.
    alias::SetPairForTests("official.invalid", "127.0.0.9");
    alias::SetEuropeForTests("127.0.0.1");
    {
        idn::net::Options behind;
        behind.clock_offset_sec = -minutes;
        const auto reply = idn::net::MasterCall("127.0.0.1", master.port(), "cancel", "Clock", keys, "", behind);
        CheckEq(reply.at("status"), "nothing_pending", "a later time is taken from the second official name");
    }
    official(true);

    // Recover and cancel are signed the same way.
    idn::net::Options wrong;
    wrong.clock_offset_sec = -minutes;
    const auto cancel = idn::net::MasterCall("127.0.0.1", master.port(), "cancel", "Clock", keys, "", wrong);
    CheckEq(cancel.at("status"), "nothing_pending", "a cancel from a wrong clock reaches the registry");
    const auto recover = idn::net::MasterCall("127.0.0.1", master.port(), "recover", "Clock", keys,
                                              "ZZZZZ-ZZZZZ-ZZZZZ-ZZZZZ", wrong);
    CheckEq(recover.at("status"), "already_yours", "so does a recover");

    // A server that talks nonsense: asked at most twice, never believed about a time no server has, and never verified.
    const std::string later = std::to_string(idn::NowUnix() + minutes);
    const std::pair<std::string, int> nonsense[] = {
        {"status=bad_clock\n", 1},
        {"status=bad_clock\nserver_time=\n", 1},
        {"status=bad_clock\nserver_time=soon\n", 1},
        {"status=bad_clock\nserver_time=-1\n", 1},
        {"status=bad_clock\nserver_time=1\n", 1},
        {"status=bad_clock\nserver_time=1000000000\n", 1},
        {"status=bad_clock\nserver_time=99999999999999999999999\n", 1},
        {"status=bad_clock\nserver_time=" + later + "\n", 2},
        {"status=ok\nticket=zz\nmaster_time=junk\nclock_off_sec=junk\n", 1},
    };
    in.options.clock_offset_sec = 0;
    for (const auto& [answer, asked] : nonsense) {
        master.SetAnswer(answer);
        hooks.have = false;
        const int posts = master.posts();
        idn::Status s;
        idn::net::Cycle(s, in, hooks, nullptr);
        Check(s.check == idn::Check::kFailed && !hooks.have, ("nonsense is not a ticket: " + answer).c_str());
        CheckEq(std::to_string(master.posts() - posts), std::to_string(asked), ("asked: " + answer).c_str());
    }
    // A later time from a name server that is not official is not asked about again.
    official(false);
    master.SetAnswer("status=bad_clock\nserver_time=" + later + "\n");
    hooks.have = false;
    const int posts = master.posts();
    idn::Status s;
    idn::net::Cycle(s, in, hooks, nullptr);
    CheckEq(std::to_string(master.posts() - posts), "1", "a later time from another name server");
}

void Client(const fs::path& tmp) {
    idtest::StartSockets();
    idtest::FakeMaster master;
    Check(master.Start(tmp / "master", 2), "the master starts (2 second hold)");
    idtest::FakeRelay relay;
    relay.Configure(master.public_key(), master.port(), true);
    relay.Start();
    idtest::FakeRelay mute;
    mute.Configure(master.public_key(), master.port(), true);
    mute.SetSilent(true);
    mute.Start();

    // A rival owns the nick first.
    uint8_t rival_seed[32];
    for (int i = 0; i < 32; ++i) rival_seed[i] = uint8_t(90 + i);
    const idn::KeyPair rival = idn::KeyPairFromSeed(rival_seed);
    std::map<std::string, std::string> reply;
    idn::ParseFields(RivalCall(master.port(), "claim", "Tester", rival, ""), reply);
    CheckEq(reply["status"], "ok", "the rival registers the nick first");
    const std::string rival_code = reply["recovery"];
    Check(CodeShape(rival_code), "and gets a recovery code");

    SetProfile("Tester", kXuid);
    idn::ApplyProfileIdentity();
    larecomp::cvar::SetFlagByName("mcla_online_enable", "false");
    larecomp::cvar::SetFlagByName("mcla_online_server", relay.Address());
    idn::StartClient();
    idn::StartClient();  // once
    Check(idn::GetStatus().check == idn::Check::kOff, "offline: the status is off");

    larecomp::cvar::SetFlagByName("mcla_online_enable", "true");
    idn::CheckNow();
    Check(WaitFor([] { return idn::GetStatus().check == idn::Check::kTaken; }, 15000), "the rival's nick is taken");
    {
        const idn::Status s = idn::GetStatus();
        CheckEq(s.owner_nick, "Tester", "the owner's spelling");
        CheckEq(s.relay, relay.CanonicalName(), "the relay as signed");
        CheckEq(s.master, master.Address(), "the master the relay named");
        Check(s.detail.find("belongs to someone else") != std::string::npos, "the detail says so");
        Check(!idn::CurrentNameNotice().empty(), "and SYSTEM LINK has something to say");
    }

    // Recover with a wrong code, then the right one.
    {
        master.FailNextSave();
        idn::RequestRecover(rival_code);
        Check(WaitFor([] { return LogHas("recover \"Tester\": storage_error"); }, 15000),
              "the failed recover save is answered storage_error");
        CheckEq(idn::TransferFailureDetail("recovery", "storage_error"),
                "The nick server could not save right now. Try again later.",
                "a failed recover save shows the plain sentence");
        master.AllowSaves();
    }
    idn::RequestRecover("ZZZZZ-ZZZZZ-ZZZZZ-ZZZZZ");
    Check(WaitFor([] { return LogHas("recover \"Tester\": bad_code"); }, 15000), "a wrong recovery code is answered bad_code");
    idn::RequestRecover(rival_code);
    Check(WaitFor([] { return idn::GetStatus().check == idn::Check::kClaimPending; }, 15000), "the right code: the nick is coming");
    {
        const idn::Status s = idn::GetStatus();
        Check(s.claim_until > idn::NowUnix() - 1, "until a time that is shown");
        Check(LogHas("recover \"Tester\": pending"), "the master's answer was pending");
    }
    // After the hold the claim goes through and the code is kept.
    std::this_thread::sleep_for(std::chrono::milliseconds(2600));
    idn::CheckNow();
    Check(WaitFor([] { return idn::GetStatus().check == idn::Check::kVerified; }, 15000), "after the hold the nick is verified");
    Check(relay.Admitted("Tester"), "the relay admitted it");
    Check(CodeShape(idn::PendingRecoveryCode()), "the master's new recovery code is kept");
    {
        std::map<std::string, std::string> kf = ReadKeyFile(IdentityDir() / (Hex16(kXuid) + ".key"));
        CheckEq(kf["code"], idn::PendingRecoveryCode(), "...in the key file");
        const std::string tickets = Slurp(IdentityDir() / (Hex16(kXuid) + ".tickets"));
        Check(tickets.rfind(idn::ToHex(master.public_key(), 32) + "=", 0) == 0, "and the ticket in the ticket file");
    }
    CheckEq(idn::GetStatus().detail, "nick verified on this server", "the detail");
    idn::Ticket cached{};
    Check(idn::CachedTicket(master.public_key(), cached) && idn::TicketNick(cached) == "Tester", "the ticket is cached for the next pass");
    Check(idn::CurrentNameNotice().empty(), "a verified name: nothing to say");

    // A relay that restarted: told it no longer knows us, the worker proves the name again long before the lease ends.
    std::this_thread::sleep_for(std::chrono::milliseconds(2500));
    const int proofs = relay.proofs();
    idn::AdmissionLost();
    Check(WaitFor([&] { return relay.proofs() > proofs; }, 9000), "a lost admission is proven again");
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    Check(relay.proofs() == proofs + 1, "once");

    // A move someone else starts is noticed while the ticket in hand is good for hours, and a nick server that gives no
    // answer costs nothing.
    {
        const auto look = [&](const char* what) {
            const int posts = master.posts();
            idn::CheckNow();
            Check(WaitFor([&] { return master.posts() > posts && idn::GetStatus().check != idn::Check::kWorking; }, 15000), what);
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        };
        std::this_thread::sleep_for(std::chrono::milliseconds(2500));
        const int quiet = master.posts(), proven = relay.proofs();
        idn::AdmissionLost();
        Check(WaitFor([&] { return relay.proofs() > proven; }, 25000), "an ordinary pass");
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        Check(master.posts() == quiet, "does not ask the nick server");
        std::map<std::string, std::string> moving;
        idn::ParseFields(RivalCall(master.port(), "recover", "Tester", rival, idn::PendingRecoveryCode()), moving);
        CheckEq(moving["status"], "pending", "the rival starts a move");
        look("the nick server is asked with a good ticket");
        CheckEq(std::to_string(idn::GetStatus().incoming_until), moving["until"], "the player is told when the nick moves");
        for (const char* answer : {"status=storage_error\n", "status=rate_limited\n", "status=ok\nticket=zz\n", "junk"}) {
            master.SetAnswer(answer);
            look("asked again");
            Check(idn::GetStatus().check == idn::Check::kVerified && idn::GetStatus().incoming_until != 0,
                  (std::string("still verified, the warning stays: ") + answer).c_str());
        }
        master.SetAnswer("");
        idn::RequestCancelTransfer();
        Check(WaitFor([] { return LogHas("cancel transfer of \"Tester\": ok"); }, 15000), "the player cancels in time");
        Check(WaitFor([] { return idn::GetStatus().check == idn::Check::kVerified && !idn::GetStatus().incoming_until; }, 15000),
              "and the warning goes");
    }

    // The player's word on whether the website may move the nick. There is no website here yet, so nothing to say.
    {
        const auto site = [](idn::SiteMoves want) {
            return WaitFor([want] { return idn::GetStatus().check == idn::Check::kVerified && idn::GetStatus().site == want; }, 15000);
        };
        Check(idn::GetStatus().site == idn::SiteMoves::kUnknown, "a master whose website moves no nicks");
        Spit(tmp / "master" / "identity_site.pub", idn::ToHex(rival.pub, 32));
        idn::CheckNow();
        Check(site(idn::SiteMoves::kOpen), "the player may allow the website");
        idn::RequestSiteMoves(true);
        Check(site(idn::SiteMoves::kAllowed), "allowed");
        std::map<std::string, std::string> mine;
        idn::ParseFields(RivalCall(master.port(), "claim", "Tester", idn::Keys(), ""), mine);
        CheckEq(mine["site"], "allowed", "the master has it");
        idn::CheckNow();
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        Check(site(idn::SiteMoves::kAllowed), "the next pass knows it too");
        idn::RequestSiteMoves(false);
        Check(site(idn::SiteMoves::kOpen), "taken back");
        idn::RequestSiteMoves(true);
        Check(site(idn::SiteMoves::kAllowed), "allowed again");
    }

    // Cancel with nothing to cancel.
    idn::RequestCancelTransfer();
    Check(WaitFor([] { return LogHas("cancel transfer of \"Tester\": nothing_pending"); }, 15000), "cancel with nothing pending is answered nothing_pending");
    {
        const std::string code = idn::PendingRecoveryCode();
        Check(CodeShape(code), "the current recovery code is known for the cancel failure check");
        std::map<std::string, std::string> pending;
        idn::ParseFields(RivalCall(master.port(), "recover", "Tester", rival, code), pending);
        CheckEq(pending["status"], "pending", "the rival starts a transfer to be cancelled");
        master.FailNextSave();
        idn::RequestCancelTransfer();
        Check(WaitFor([] { return LogHas("cancel transfer of \"Tester\": storage_error"); }, 15000),
              "the cancel failure logs the raw storage_error");
        CheckEq(idn::TransferFailureDetail("cancel", "storage_error"),
                "The nick server could not save right now. Try again later.",
                "a failed cancel save shows the plain sentence");
        master.AllowSaves();
        // Nobody cancels: the nick is gone, and the game says so before its ticket runs out.
        std::this_thread::sleep_for(std::chrono::milliseconds(2600));
        std::map<std::string, std::string> moved;
        idn::ParseFields(RivalCall(master.port(), "claim", "Tester", rival, ""), moved);
        CheckEq(moved["transferred"], "1", "the rival gets the nick after the wait");
        idn::CheckNow();
        Check(WaitFor([] { return idn::GetStatus().check == idn::Check::kTaken; }, 15000), "a lost nick is noticed");
        Check(!idn::GetStatus().incoming_until && !idn::CurrentNameNotice().empty(), "and shown as taken");
        Check(idn::GetStatus().site == idn::SiteMoves::kUnknown, "with nothing to allow for a nick that is not ours");
    }

    // A relay that does not answer; then online off.
    larecomp::cvar::SetFlagByName("mcla_online_server", mute.Address());
    idn::CheckNow();
    Check(WaitFor([] { return idn::GetStatus().check == idn::Check::kNoAnswer; }, 20000), "a relay that does not answer");
    CheckEq(idn::GetStatus().detail, "the server does not answer nick checks (older relay, or offline)", "the detail");
    larecomp::cvar::SetFlagByName("mcla_online_enable", "false");
    Check(WaitFor([] { return idn::GetStatus().check == idn::Check::kOff; }, 6000), "online off: the status is off again");
    Check(idn::GetStatus().generation > 5, "the status generation counted the changes");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: identity_adapter_test fresh|existing|unreadable|legacy|legacyxuid|ops|client|setaside2|importkeeps|locked|busy|temporary|saves|copies|held|firstheld|nolockfile|nolocks\n");
        return 2;
    }
    const std::string scenario = argv[1];
#if __has_include("../identity_core.h")
    if (scenario == "importchild" && argc == 3) {
        const fs::path folder = argv[2];
        SetEnvironment(folder / "appdata");
        SetProfile("Tester", kXuid);
        idn::ApplyProfileIdentity();
        return !idn::PendingRecoveryCode().empty() &&
               idn::ImportBackup(folder / "golden.lrid", "correct horse battery staple", nullptr) ? 0 : 1;
    }
#endif
    idtest::Scratch scratch("adapter_" + scenario);
    SetEnvironment(scratch.path() / "appdata");
    if (scenario == "fresh") Fresh(scratch.path());
    else if (scenario == "existing") Existing(scratch.path());
    else if (scenario == "unreadable") Unreadable(scratch.path());
    else if (scenario == "legacy") Legacy(scratch.path());
    else if (scenario == "legacyxuid") LegacyXuid(scratch.path());
    else if (scenario == "ops") Ops(scratch.path());
#if __has_include("../identity_core.h")
    else if (scenario == "held" || scenario == "firstheld" || scenario == "nolockfile" || scenario == "nolocks")
        ProfileLock(scenario);
    else if (scenario == "copies") TwoCopies(scratch.path(), argv[0]);
    else if (scenario == "saves") Saves(scratch.path());
#endif
    else if (scenario == "temporary") Temporary(scratch.path());
    else if (scenario == "client") Client(scratch.path());
    else if (scenario == "wrongclock") WrongClock(scratch.path());
    else if (scenario == "setaside2") SetAsideTwice(scratch.path());
    else if (scenario == "importkeeps") ImportKeepsOldKey(scratch.path());
#ifdef _WIN32
    else if (scenario == "locked") UnreadableAndLocked(scratch.path());
    else if (scenario == "busy") KeyHeldOpen(scratch.path());
#endif
    else {
        std::printf("unknown scenario\n");
        return 2;
    }
    // What the code logged, for comparing before and after the split (the scratch folder's path is replaced).
    const std::string root = scratch.path().string();
    for (std::string line : idstub::LogLines()) {
        for (size_t at; (at = line.find(root)) != std::string::npos;) line.replace(at, root.size(), "<TMP>");
        std::printf("LOG %s\n", line.c_str());
    }
    std::printf("identity_adapter_test[%s]: %d checks, %d failed\n", scenario.c_str(), g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}

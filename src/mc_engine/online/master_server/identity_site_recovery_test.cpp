// The website's requests to the nick registry: site-recover, site-cancel, site-status; and the owner's word on them:
// site-allow, site-forbid.
// Standalone, no network: the registry on a scratch folder (exit 0 = passed).
#include "identity_registry.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

namespace id = larecomp::identity;
namespace fs = std::filesystem;

namespace larecomp::identity {
struct RegistryLimitsProbe {
    static void OpenedAt(Registry& registry, int64_t at) { registry.opened_at_ = at; }
};
}  // namespace larecomp::identity

namespace {

using Fields = std::map<std::string, std::string>;

int g_failures = 0;
void Check(bool ok, const std::string& what) {
    if (ok) return;
    ++g_failures;
    std::printf("FAIL: %s\n", what.c_str());
}

id::KeyPair Key(uint8_t fill) {
    uint8_t seed[32] = {fill};
    return id::KeyPairFromSeed(seed);
}

std::string Pub(const id::KeyPair& k) { return id::ToHex(k.pub, 32); }

Fields Send(id::Registry& reg, const std::string& body) {
    Fields f;
    id::ParseFields(reg.Handle(body, "127.0.0.1"), f);
    return f;
}

// What a player's game sends.
std::string PlayerBody(const id::KeyPair& key, const std::string& op, const std::string& nick, const std::string& code = "") {
    const int64_t now = id::NowUnix();
    const std::string salt = id::NewSalt();
    uint8_t sig[64];
    id::Sign(sig, key, id::RequestMessage(op, nick, Pub(key), now, salt, id::CanonicalCode(code)));
    return "op=" + op + "\nnick=" + nick + "\npubkey=" + Pub(key) + "\ntime=" + std::to_string(now) + "\nsalt=" + salt +
           "\nsig=" + id::ToHex(sig, 64) + "\ncode=" + code + "\n";
}
Fields Player(id::Registry& reg, const id::KeyPair& key, const std::string& op, const std::string& nick,
              const std::string& code = "") {
    return Send(reg, PlayerBody(key, op, nick, code));
}

struct Ask {
    std::string op = "site-recover";
    std::string nick = "Elizabeth";
    std::string linked, pub, master;
    int64_t time = id::NowUnix();
    bool capitals = false;  // the signature in capital letters
    std::string salt = id::NewSalt();
};

std::string Body(const id::KeyPair& site, const Ask& a) {
    uint8_t sig[64];
    id::Sign(sig, site, id::SiteRequestMessage(a.master, a.op, a.nick, a.linked, a.pub, a.time, a.salt));
    std::string hex = id::ToHex(sig, 64);
    if (a.capitals)
        for (char& c : hex)
            if (c >= 'a' && c <= 'f') c = char(c - 'a' + 'A');
    return "op=" + a.op + "\nnick=" + a.nick + "\nlinked=" + a.linked + "\npubkey=" + a.pub + "\ntime=" +
           std::to_string(a.time) + "\nsalt=" + a.salt + "\nsig=" + hex + "\n";
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const fs::path root = fs::temp_directory_path() /
        ("larecomp_site_recovery_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    int folders = 0;
    const id::KeyPair site = Key(1), old_pc = Key(2), new_pc = Key(3), thief = Key(4);
    std::string error;

    const auto config = [&] {
        id::RegistryConfig c;
        const fs::path dir = root / std::to_string(++folders);
        fs::create_directories(dir);
        std::ofstream(dir / "identity_site.pub") << Pub(site) << "\n";
        c.dir = dir.string() + "/";
        return c;
    };
    const auto ask_for = [&](id::Registry& reg, const std::string& op) {
        Ask a;
        a.op = op;
        a.linked = Pub(old_pc);
        a.pub = Pub(new_pc);
        a.master = id::ToHex(reg.public_key(), 32);
        return a;
    };

    {
        const id::RegistryConfig c = config();
        id::Registry reg;
        Check(reg.Open(c, &error), "open: " + error);
        Check(c.site_hold_sec == 7 * 86400 && c.transfer_hold_sec == 7 * 86400, "7 days either way");
        std::string code = Player(reg, old_pc, "claim", "Elizabeth")["recovery"];
        Check(!code.empty(), "the old PC registers the nick");

        // Refusals change nothing.
        const auto refused = [&](const std::string& body, const std::string& status, const std::string& what) {
            Check(Send(reg, body)["status"] == status, what);
            Check(!Player(reg, old_pc, "claim", "Elizabeth").count("transfer_pending_until"), "nothing pending after: " + what);
        };
        // Nobody linked it: the website cannot touch it, whatever it says.
        Check(Player(reg, old_pc, "claim", "Elizabeth")["site"] == "open", "the owner is told that it may allow the website");
        refused(Body(site, ask_for(reg, "site-recover")), "not_allowed", "a nick whose owner never allowed it");
        Check(Player(reg, thief, "site-allow", "Elizabeth")["status"] == "not_owner", "only the owner can allow it");
        Check(Player(reg, site, "site-allow", "Elizabeth")["status"] == "not_owner", "so the website cannot");
        Check(Player(reg, old_pc, "site-allow", "Nobody")["status"] == "not_owner", "nor anyone a nick that is not there");
        std::string word = PlayerBody(old_pc, "site-forbid", "Elizabeth");
        Check(Send(reg, word)["status"] == "ok", "nothing to take back");
        word.replace(word.find("site-forbid"), 11, "site-allow");
        Check(Send(reg, word)["status"] == "bad_signature", "a word taken back does not turn into one given");
        refused(Body(site, ask_for(reg, "site-recover")), "not_allowed", "still not allowed");
        const std::string given = PlayerBody(old_pc, "site-allow", "elizab3th");
        Check(Send(reg, given)["site"] == "allowed", "the owner allows it");
        Check(Player(reg, old_pc, "claim", "Elizabeth")["site"] == "allowed", "and is told so from then on");
        Check(Player(reg, old_pc, "site-forbid", "Elizabeth")["site"] == "open", "and takes it back");
        Check(Send(reg, given)["status"] == "replay", "a copy of the word given does not bring it back");
        refused(Body(site, ask_for(reg, "site-recover")), "not_allowed", "taken back");
        Check(Player(reg, old_pc, "site-allow", "Elizabeth")["status"] == "ok", "allowed again");

        Ask a = ask_for(reg, "site-recover");
        refused(Body(thief, a), "bad_signature", "signed by another key");
        refused(Body(old_pc, a), "bad_signature", "signed by the player's own key");
        a.master = Pub(thief);
        refused(Body(site, a), "bad_signature", "signed for another master");
        a = ask_for(reg, "site-recover");
        std::string body = Body(site, a);
        body.replace(body.find(Pub(new_pc)), 64, Pub(thief));
        refused(body, "bad_signature", "the new key swapped on the way");
        body = Body(site, ask_for(reg, "site-status"));
        body.replace(body.find("site-status"), 11, "site-recover");
        refused(body, "bad_signature", "a look-up turned into a recovery");
        for (const int64_t off : {-id::kSiteClockSkewSec - 5, id::kSiteClockSkewSec + 5}) {
            id::RegistryLimitsProbe::OpenedAt(reg, 0);
            a = ask_for(reg, "site-recover");
            a.time += off;
            refused(Body(site, a), "bad_clock", "a request too old or too new");
        }
        id::RegistryLimitsProbe::OpenedAt(reg, id::NowUnix());
        a = ask_for(reg, "site-recover");
        a.time -= 30;
        refused(Body(site, a), "bad_clock", "a request from before the server started");
        a = ask_for(reg, "site-recover");
        a.linked = Pub(thief);
        refused(Body(site, a), "not_linked_key", "the nick belongs to a key the account was not linked with");
        a = ask_for(reg, "site-recover");
        a.nick = "Nobody";
        refused(Body(site, a), "unknown_nick", "a nick nobody has");
        a = ask_for(reg, "site-recover");
        a.pub = Pub(old_pc);
        refused(Body(site, a), "moved", "the owner's own key");
        a.pub = std::string(64, '0');
        refused(Body(site, a), "bad_request", "no key at all");
        refused("op=site-recover\nnick=Elizabeth\n", "bad_request", "an empty request");

        // The move: it waits, the look-alike spelling is the same nick, and asking again does not restart the wait.
        a = ask_for(reg, "site-recover");
        a.nick = "elizab3th";
        const std::string first = Body(site, a);
        Fields r = Send(reg, first);
        const int64_t until = std::atoll(r["until"].c_str());
        Check(r["status"] == "pending" && std::llabs(until - (id::NowUnix() + 7 * 86400)) <= 2, "a recovery waits 7 days");
        Check(Player(reg, new_pc, "claim", "Elizabeth")["status"] == "pending", "the new PC has to wait");
        Check(Player(reg, old_pc, "claim", "Elizabeth")["transfer_pending_until"] == r["until"], "the old PC is told");
        Check(Send(reg, Body(site, ask_for(reg, "site-status")))["until"] == r["until"], "the website sees it waiting");
        Check(Send(reg, Body(site, ask_for(reg, "site-recover")))["until"] == r["until"], "asked again, the same date");
        // Nor does the code of the same player afterwards.
        Check(Player(reg, new_pc, "recover", "Elizabeth", code)["until"] == r["until"], "the code does not move the date back");

        // The old PC cancels; a copy of the request does not start it again.
        r = Player(reg, old_pc, "cancel", "Elizabeth");
        Check(r["status"] == "ok" && !r["recovery"].empty(), "the old PC cancels");
        code = r["recovery"];
        refused(first, "replay", "the same request again");
        a.capitals = true;
        refused(Body(site, a), "replay", "the same request with its signature in capitals");
        Check(Send(reg, Body(site, ask_for(reg, "site-status")))["status"] == "nothing_pending", "the website sees it cancelled");
        Check(Player(reg, new_pc, "claim", "Elizabeth")["status"] == "taken", "the new PC gets nothing");

        // The owner said no: the website may not try again for 7 days, a new start of the server included.
        r = Send(reg, Body(site, ask_for(reg, "site-recover")));
        Check(r["status"] == "blocked" && std::llabs(std::atoll(r["until"].c_str()) - (id::NowUnix() + 7 * 86400)) <= 2,
              "blocked after a cancel: " + r["status"]);
        Check(!Player(reg, old_pc, "claim", "Elizabeth").count("transfer_pending_until"), "nothing pending while blocked");
        Check(reg.Open(c, &error), "open again: " + error);
        id::RegistryLimitsProbe::OpenedAt(reg, 0);
        refused(Body(site, ask_for(reg, "site-recover")), "blocked", "still blocked after a restart");
        // The recovery code does not go through the website.
        Check(Player(reg, new_pc, "recover", "Elizabeth", code)["status"] == "pending", "the code still works");
    }
    {
        id::RegistryConfig c = config();
        c.site_block_sec = 0;
        c.site_hold_sec = 24 * 3600;
        id::Registry reg;
        Check(reg.Open(c, &error), "open: " + error);
        std::string code = Player(reg, old_pc, "claim", "Elizabeth")["recovery"];
        Player(reg, old_pc, "site-allow", "Elizabeth");
        const auto refused = [&](const std::string& body, const std::string& status, const std::string& what) {
            Check(Send(reg, body)["status"] == status, what);
            Check(!Player(reg, old_pc, "claim", "Elizabeth").count("transfer_pending_until"), "nothing pending after: " + what);
        };
        Check(Send(reg, Body(site, ask_for(reg, "site-recover")))["status"] == "pending", "a first start");
        code = Player(reg, old_pc, "cancel", "Elizabeth")["recovery"];
        Fields r;

        // The website cancels its own move only, and the recovery code stays good.
        Check(Send(reg, Body(site, ask_for(reg, "site-recover")))["status"] == "pending", "started again");
        Check(Send(reg, Body(site, ask_for(reg, "site-cancel")))["status"] == "ok", "the website cancels");
        Check(Send(reg, Body(site, ask_for(reg, "site-cancel")))["status"] == "nothing_pending", "once");
        r = Player(reg, thief, "recover", "Elizabeth", code);
        Check(r["status"] == "pending" && std::atoll(r["until"].c_str()) > id::NowUnix() + 6 * 86400, "a code still waits 7 days");
        Check(Send(reg, Body(site, ask_for(reg, "site-cancel")))["status"] == "nothing_pending", "not the website's to cancel");
        Check(Player(reg, thief, "claim", "Elizabeth")["status"] == "pending", "so it is still waiting");
        Check(Send(reg, Body(site, ask_for(reg, "site-status")))["status"] == "replaced", "and the website is told so");

        // A shorter wait for the website replaces a longer one of the same key.
        Player(reg, new_pc, "recover", "Elizabeth", code);
        r = Send(reg, Body(site, ask_for(reg, "site-recover")));
        Check(r["status"] == "pending" && std::atoll(r["until"].c_str()) <= id::NowUnix() + 24 * 3600, "7 days become 24 hours");
        // That was the third start of the day.
        Check(Player(reg, old_pc, "cancel", "Elizabeth")["status"] == "ok", "cancelled again");
        refused(Body(site, ask_for(reg, "site-recover")), "rate_limited", "a fourth start for the nick in a day");

        // Without the key file the website can do nothing, and at once.
        fs::remove(fs::path(c.dir) / "identity_site.pub");
        refused(Body(site, ask_for(reg, "site-recover")), "not_available", "switched off");
        Check(!Player(reg, old_pc, "claim", "Elizabeth").count("site"), "and the owner is not asked for a word");
        Check(Player(reg, old_pc, "site-allow", "Elizabeth")["status"] == "not_available", "nor can give one");
        std::ofstream(fs::path(c.dir) / "identity_site.pub") << "not a key\n";
        refused(Body(site, ask_for(reg, "site-recover")), "not_available", "a damaged key file");
        std::ofstream(fs::path(c.dir) / "identity_site.pub") << std::string(64, '0') << "\n";
        refused(Body(site, ask_for(reg, "site-recover")), "not_available", "a key of zeros");
    }
    {
        id::RegistryConfig c = config();
        c.site_hold_sec = 0;
        id::Registry reg;
        Check(reg.Open(c, &error), "open: " + error);
        Player(reg, old_pc, "claim", "Elizabeth");
        Player(reg, old_pc, "site-allow", "Elizabeth");
        Check(reg.Open(c, &error), "open again: " + error);  // the word is kept
        id::RegistryLimitsProbe::OpenedAt(reg, 0);
        Check(Send(reg, Body(site, ask_for(reg, "site-recover")))["status"] == "pending", "started");
        Check(Player(reg, old_pc, "claim", "Elizabeth")["status"] == "ok", "nothing moves until the new PC comes for it");
        Fields r = Player(reg, new_pc, "claim", "Elizabeth");
        Check(r["status"] == "ok" && r["transferred"] == "1" && !r["recovery"].empty(), "after the wait the nick moves");
        Check(Player(reg, old_pc, "claim", "Elizabeth")["status"] == "taken", "the old PC lost it");
        Check(Send(reg, Body(site, ask_for(reg, "site-status")))["status"] == "moved", "the website sees it moved");
        // The account still holds the old key: it cannot take the nick from its new owner.
        Ask a = ask_for(reg, "site-recover");
        a.pub = Pub(thief);
        Check(Send(reg, Body(site, a))["status"] == "not_linked_key", "an old link says nothing any more");
        // The old owner's word ended with its key: the new one gives its own.
        a.linked = Pub(new_pc);
        Check(Send(reg, Body(site, a))["status"] == "not_allowed", "the word does not move with the nick");
        Check(r["site"] == "open", "and the new owner is asked for one");
    }
    {
        id::RegistryConfig c = config();
        c.site_recover_per_day = 2;
        id::Registry reg;
        Check(reg.Open(c, &error), "open: " + error);
        std::string statuses;
        for (const char* nick : {"One", "Two", "Three"}) {
            Player(reg, old_pc, "claim", nick);
            Player(reg, old_pc, "site-allow", nick);
            Ask a = ask_for(reg, "site-recover");
            a.nick = nick;
            statuses += Send(reg, Body(site, a))["status"] + " ";
        }
        Check(statuses == "pending pending rate_limited ", "a limit for the whole day: " + statuses);
    }
    std::error_code ec;
    fs::remove_all(root, ec);
    std::printf("identity site recovery: %d failure(s)\n", g_failures);
    return g_failures ? 1 : 0;
}

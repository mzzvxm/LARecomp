// The request for a website code (site_link_core.h, site_link.cpp), with a made-up player and master. No game, no SDK.
//   larecomp_site_link_test              the checks that need no website (exit 0 = passed)
//   larecomp_site_link_test pubkey       the made-up master's public key, for SITE_MASTER_PUBKEY of a test website
//   larecomp_site_link_test <address>    asks that website for a code, as the game does (exit 0 = got one)
//   larecomp_site_link_test <address> recover|status   the same for a recovery, or whether the name is linked
//   larecomp_site_link_test <address> status <ticket>  with a real master's ticket, in hex, for the made-up player
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <thread>

#include "settings/larecomp_settings.h"

#include "mc_engine/online/identity/identity_client.h"
#include "mc_engine/online/identity/identity_store.h"
#include "mc_engine/online/identity/site_link.h"
#include "mc_engine/online/identity/site_link_core.h"

namespace {

namespace id = larecomp::identity;

int g_failures = 0;
bool g_verified = true;
std::atomic<bool> g_asked = false;
std::atomic<id::SiteMoves> g_moves = id::SiteMoves::kUnknown;
std::atomic<int> g_told = 0;     // what the master was told: 1 allow, -1 forbid
id::Ticket g_ticket{};           // a real master's, from the command line
std::atomic<int> g_tickets = 0;  // times the ticket was read, which every question to the website needs

void Check(bool ok, const std::string& what) {
    if (ok) return;
    ++g_failures;
    std::printf("FAIL: %s\n", what.c_str());
}

id::KeyPair MadeUpKeys(uint8_t fill) {
    uint8_t seed[32];
    std::memset(seed, fill, sizeof(seed));
    id::KeyPair k;
    crypto_eddsa_key_pair(k.secret, k.pub, seed);
    return k;
}
const id::KeyPair& Player() {
    static const id::KeyPair k = MadeUpKeys(0x11);
    return k;
}
const id::KeyPair& Master() {
    static const id::KeyPair k = MadeUpKeys(0x22);
    return k;
}

id::Ticket MadeUpTicket() {
    const std::string nick = "Test Racer";
    id::Ticket t{};
    t.body.version = id::kTicketVersion;
    t.body.nick_len = uint8_t(nick.size());
    std::memcpy(t.body.nick, nick.data(), nick.size());
    std::memcpy(t.body.pubkey, Player().pub, 32);
    t.body.expires = uint64_t(id::NowUnix() + 3600);
    id::Sign(t.sig, Master(), id::TicketMessage(t.body));
    return t;
}

id::SiteLink Wait() {
    for (int i = 0; i < 300 && id::GetSiteLink().working; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    return id::GetSiteLink();
}

void TestAddress() {
    id::SiteAddress a;
    Check(id::ParseSite("https://larecomp.com", a) && a.secure && a.host == "larecomp.com" && a.port == 443 &&
              a.authority == "larecomp.com", "the website");
    Check(id::ParseSite("http://localhost:8090", a) && !a.secure && a.host == "localhost" && a.port == 8090 &&
              a.authority == "localhost:8090", "a website on this PC");
    for (const char* bad : {"", "larecomp.com", "http://larecomp.com", "http://larecomp.com:80", "https://", "https://a/b", "https://a:1",
                            "https://user@a", "http://localhost", "http://localhost:0", "http://localhost:99999", "http://localhost:80/x",
                            "http://localhost.evil.com:80", "file://x", "https://a b"})
        Check(!id::ParseSite(bad, a), std::string("refused: ") + bad);
}

void TestBody() {
    id::SiteAddress site;
    id::ParseSite("https://larecomp.com", site);
    std::map<std::string, std::string> f;
    id::ParseFields(id::SiteLinkBody(site, Player(), id::AskWithTicket("link", MadeUpTicket()), 1234567890, "0123456789abcdef"), f);
    Check(f["op"] == "link" && f["nick"] == "Test Racer" && f["time"] == "1234567890" && f["salt"] == "0123456789abcdef", "the fields");
    Check(f["ticket"].size() == 244 && f["sig"].size() == 128 && f["pubkey"].size() == 64, "the sizes of the hex fields");
    uint8_t sig[64];
    for (size_t i = 0; i < 64; ++i) sig[i] = uint8_t(std::stoi(f["sig"].substr(i * 2, 2), nullptr, 16));
    const std::string tail = "|link|Test Racer|" + f["pubkey"] + "|1234567890|0123456789abcdef|" + f["ticket"];
    Check(id::CheckSignature(sig, Player().pub, "LRID-site-v1|larecomp.com" + tail), "the signature is over the documented text");
    Check(!id::CheckSignature(sig, Player().pub, "LRID-site-v1|other.com" + tail), "and is worth nothing on another site");
    f.clear();
    id::ParseFields(id::SiteLinkBody(site, Player(), id::AskToRecover("Lost Racer"), 1234567890, "0123456789abcdef"), f);
    Check(f["op"] == "recover" && f["nick"] == "Lost Racer" && f.count("ticket") && f["ticket"].empty(), "a recovery has no ticket");
    id::FromHex(f["sig"], sig, 64);
    Check(id::CheckSignature(sig, Player().pub, "LRID-site-v1|larecomp.com|recover|Lost Racer|" + f["pubkey"] +
                                                    "|1234567890|0123456789abcdef|"), "and signs its own name");
}

void TestAnswer() {
    const auto read = [](long http, const char* body) { return id::ReadSiteLinkAnswer(http, body); };
    const auto good = read(200, "status=ok\nserver_time=1\ncode=AB12-CD34\nexpires_in=600\n");
    Check(good.code == "AB12-CD34" && good.seconds == 600 && good.problem.empty(), "a good answer");
    for (const char* body : {"", "status=ok\n", "status=ok\ncode=AB12CD34\nexpires_in=600\n", "status=ok\ncode=ab12-cd34\nexpires_in=600\n",
                             "status=ok\ncode=AB12-CD34\n", "status=ok\ncode=AB12-CD34\nexpires_in=999999\n", "status=bad_signature\n",
                             "<html>hello</html>"}) {
        const auto a = read(200, body);
        Check(a.code.empty() && !a.problem.empty(), std::string("no code, and a reason, for: ") + body);
    }
    for (long http : {0L, 302L, 400L, 404L, 429L, 500L}) {
        const auto a = read(http, "status=ok\ncode=AB12-CD34\nexpires_in=600\n");
        Check(a.code.empty() && !a.problem.empty(), "no code with HTTP " + std::to_string(http));
    }
}

void TestLinked() {
    using L = id::SiteLinked;
    Check(id::ReadSiteLinked(200, "status=ok\nlinked=1\nrecover=1\n") == L::kYes, "linked");
    Check(id::ReadSiteLinked(200, "status=ok\nlinked=0\nrecover=1\n") == L::kNo, "not linked");
    for (const char* body : {"", "status=ok\n", "status=ok\nlinked=0\nrecover=0\n", "status=ok\nlinked=2\nrecover=1\n",
                             "status=bad_request\nlinked=0\nrecover=1\n", "status=not_owner\n"})
        Check(id::ReadSiteLinked(200, body) == L::kUnknown, std::string("not known: ") + body);
    for (long http : {0L, 400L, 404L, 429L, 500L})
        Check(id::ReadSiteLinked(http, "status=ok\nlinked=0\nrecover=1\n") == L::kUnknown, "not known with HTTP " + std::to_string(http));
    Check(id::ReadSiteLinkAnswer(200, "status=not_linked\n").problem.find("not linked") != std::string::npos, "a name nobody linked");
    Check(id::ReadSiteLinkAnswer(200, "status=not_available\n").problem.find("yet") != std::string::npos, "a site without recovery");
}

// When the website may be asked about the name, and what its answers lead to.
void TestWhenToAsk() {
    using M = id::SiteMoves;
    using L = id::SiteLinked;
    for (const M moves : {M::kUnknown, M::kOpen})
        for (const bool live : {false, true})
            Check(id::SiteAskGap(false, live, moves).count() == 0, "never before the player asked for a code");
    Check(id::SiteAskGap(true, true, M::kOpen) == std::chrono::seconds(30), "often while the code may be typed");
    Check(id::SiteAskGap(true, false, M::kOpen) == std::chrono::minutes(10), "until it is settled");
    Check(id::SiteAskGap(true, false, M::kUnknown).count() == 0, "a master whose website moves no names");
    Check(id::SiteAskGap(false, false, M::kAllowed) == std::chrono::hours(6), "a linked name");

    const auto step = [](bool asked, bool live, M moves, L answer, bool want_asked, int want_moves, const char* what) {
        const id::SiteStep s = id::AfterSiteAnswer(asked, live, moves, answer);
        Check(s.asked == want_asked && s.moves == want_moves, what);
    };
    step(true, true, M::kOpen, L::kYes, true, 1, "linked: the master is told");
    step(true, false, M::kAllowed, L::kYes, false, 0, "linked and told: settled");
    step(true, false, M::kUnknown, L::kYes, true, 0, "linked, and a master with nothing to tell yet");
    step(true, true, M::kOpen, L::kNo, true, 0, "the code is not typed yet");
    step(true, false, M::kOpen, L::kNo, false, 0, "the code ran out");
    step(false, false, M::kAllowed, L::kNo, false, -1, "removed on the website: the master is told");
    step(true, false, M::kOpen, L::kUnknown, true, 0, "no answer changes nothing");
    step(false, false, M::kAllowed, L::kUnknown, false, 0, "nor for a linked name");
}

// A player who never asked for a code: nothing goes to the website, however long the game runs.
void TestSilence() {
    larecomp::cvar::SetFlagByName("online_site", "http://localhost:1");
    for (const id::SiteMoves moves : {id::SiteMoves::kUnknown, id::SiteMoves::kOpen}) {
        g_moves = moves;
        g_tickets = 0;
        for (int i = 0; i < 50; ++i) id::WatchSiteLink();
        Check(g_tickets == 0, "silent before a code is asked for");
    }
    g_asked = true;
    id::WatchSiteLink();
    Check(g_tickets == 1, "asks once a code was given out");
    for (int i = 0; i < 50; ++i) id::WatchSiteLink();
    Check(g_tickets == 1, "and not every time");
    std::this_thread::sleep_for(std::chrono::seconds(3));  // nobody answers at that address
    Check(g_asked && g_told == 0, "no answer changes nothing");
    g_asked = false;
    g_moves = id::SiteMoves::kUnknown;
}

// The website refuses a request more than ten minutes from its own clock and says its time.
void TestWrongClock() {
    struct Reply {
        long status;
        std::string body;
    };
    id::SiteAddress site;
    id::ParseSite("https://larecomp.com", site);
    const int64_t real = id::NowUnix();
    const int64_t off = 179 * 60;
    // The PC's clock, changed between requests.
    for (const int64_t pc : {real + off, real - off, real, real + off}) {
        int asked = 0;
        const auto reply = id::PostSiteRequest(site, Player(), id::AskWithTicket("link", MadeUpTicket()), pc, [&](const std::string& body) {
            ++asked;
            std::map<std::string, std::string> f;
            id::ParseFields(body, f);
            const int64_t signed_at = std::atoll(f["time"].c_str());
            if (std::llabs(signed_at - real) > 600)
                return Reply{400, "status=bad_clock\nserver_time=" + std::to_string(real) + "\n"};
            return Reply{200, "status=ok\ncode=AB12-CD34\nexpires_in=600\n"};
        });
        Check(id::ReadSiteLinkAnswer(reply.status, reply.body).code == "AB12-CD34", "a code whatever the clock says");
        Check(asked == (pc == real ? 1 : 2), "asked again only when refused");
    }
    const std::pair<const char*, int> nonsense[] = {
        {"status=bad_clock\n", 1},
        {"status=bad_clock\nserver_time=soon\n", 1},
        {"status=bad_clock\nserver_time=-1\n", 1},
        {"status=bad_clock\nserver_time=1\n", 1},
        {"status=bad_clock\nserver_time=99999999999999999999\n", 1},
        {"status=bad_clock\nserver_time=2000000000\n", 2},
        {"status=not_owner\nserver_time=2000000000\n", 1},
    };
    for (const auto& [body, times] : nonsense) {
        int asked = 0;
        const auto reply = id::PostSiteRequest(site, Player(), id::AskWithTicket("link", MadeUpTicket()), real, [&, answer = body](const std::string&) {
            ++asked;
            return Reply{400, answer};
        });
        Check(asked == times && id::ReadSiteLinkAnswer(reply.status, reply.body).code.empty(),
              std::string("no code, asked ") + std::to_string(times) + " times: " + body);
    }
}

void TestRequests() {
    larecomp::cvar::SetFlagByName("online_site", "http://localhost:1");
    id::RequestSiteCode();
    id::SiteLink link = Wait();
    Check(link.code.empty() && link.problem.find("did not answer") != std::string::npos, "nobody there: " + link.problem);
    g_verified = false;
    id::RequestSiteCode();
    link = Wait();
    Check(link.code.empty() && link.problem.find("not verified") != std::string::npos, "a name not verified: " + link.problem);
    g_verified = true;
    larecomp::cvar::SetFlagByName("online_site", "ftp://x");
    id::RequestSiteCode();
    link = Wait();
    Check(link.code.empty() && link.problem.find("not valid") != std::string::npos, "an address that is not one: " + link.problem);
    Check(id::SiteName().empty() && id::SiteCodePage().empty(), "and it has no name to show");
}

}  // namespace

// The player's identity, as site_link.cpp asks for it.
namespace larecomp::identity {
bool KeyStored() { return true; }
std::string Nick() { return "Test Racer"; }
bool RestartNeeded() { return false; }
KeyPair Keys() { return Player(); }
bool VerifiedTicket(Ticket& out) {
    ++g_tickets;
    out = g_ticket.body.version ? g_ticket : MadeUpTicket();
    return g_verified;
}
Status GetStatus() {
    Status s;
    s.check = g_verified ? Check::kVerified : Check::kFailed;
    s.site = g_moves;
    return s;
}
bool SiteAsked() { return g_asked; }
void SetSiteAsked(bool asked) { g_asked = asked; }
void RequestSiteMoves(bool allow) { g_told = allow ? 1 : -1; }
}  // namespace larecomp::identity

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "pubkey") == 0) {
        std::printf("%s\n", id::ToHex(Master().pub, 32).c_str());
        return 0;
    }
    if (argc == 4 && !id::FromHex(argv[3], reinterpret_cast<uint8_t*>(&g_ticket), sizeof(g_ticket))) return 1;
    if ((argc == 3 || argc == 4) && std::strcmp(argv[2], "status") == 0) {
        larecomp::cvar::SetFlagByName("online_site", argv[1]);
        g_asked = true;
        g_moves = id::SiteMoves::kOpen;
        id::WatchSiteLink();
        for (int i = 0; i < 100 && id::GetSiteLinked() == id::SiteLinked::kUnknown; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const id::SiteLinked linked = id::GetSiteLinked();
        std::printf("told=%d linked=%s\n", g_told.load(), linked == id::SiteLinked::kYes ? "yes" : linked == id::SiteLinked::kNo ? "no" : "unknown");
        return linked == id::SiteLinked::kUnknown ? 1 : 0;
    }
    if (argc == 2 || (argc == 3 && std::strcmp(argv[2], "recover") == 0)) {
        larecomp::cvar::SetFlagByName("online_site", argv[1]);
        id::RequestSiteCode(argc == 3 ? id::SiteCode::kRecover : id::SiteCode::kLink);
        const id::SiteLink link = Wait();
        std::printf("code=%s seconds=%d problem=%s\n", link.code.c_str(), link.seconds_left, link.problem.c_str());
        return link.code.empty() ? 1 : 0;
    }
    TestAddress();
    TestBody();
    TestAnswer();
    TestLinked();
    TestWhenToAsk();
    TestSilence();
    TestWrongClock();
    TestRequests();
    if (g_failures == 0) std::printf("site_link_test: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}

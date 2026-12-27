// The request for a website code (site_link_core.h, site_link.cpp), with a made-up player and master. No game, no SDK.
//   larecomp_site_link_test              the checks that need no website (exit 0 = passed)
//   larecomp_site_link_test pubkey       the made-up master's public key, for SITE_MASTER_PUBKEY of a test website
//   larecomp_site_link_test friends <address> <list file> [command...]
//                                        carries the commands out on that friend list and shares it, as the game does
//   larecomp_site_link_test <address>    asks that website for a code, as the game does (exit 0 = got one)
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
#include "mc_engine/online/identity/site_post.h"
#include "mc_engine/online/friends/site_friends_core.h"

namespace {

namespace id = larecomp::identity;

int g_failures = 0;
bool g_verified = true;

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
    id::ParseFields(id::SiteLinkBody(site, Player(), MadeUpTicket(), 1234567890, "0123456789abcdef"), f);
    Check(f["op"] == "link" && f["nick"] == "Test Racer" && f["time"] == "1234567890" && f["salt"] == "0123456789abcdef", "the fields");
    Check(f["ticket"].size() == 244 && f["sig"].size() == 128 && f["pubkey"].size() == 64, "the sizes of the hex fields");
    uint8_t sig[64];
    for (size_t i = 0; i < 64; ++i) sig[i] = uint8_t(std::stoi(f["sig"].substr(i * 2, 2), nullptr, 16));
    const std::string tail = "|link|Test Racer|" + f["pubkey"] + "|1234567890|0123456789abcdef|" + f["ticket"];
    Check(id::CheckSignature(sig, Player().pub, "LRID-site-v1|larecomp.com" + tail), "the signature is over the documented text");
    Check(!id::CheckSignature(sig, Player().pub, "LRID-site-v1|other.com" + tail), "and is worth nothing on another site");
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
        const auto reply = id::PostSiteRequest(site, Player(), MadeUpTicket(), pc, [&](const std::string& body) {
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
        const auto reply = id::PostSiteRequest(site, Player(), MadeUpTicket(), real, [&, answer = body](const std::string&) {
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

// One round of the game's sharing (friends.cpp, Website): the state after it, and what the player is told.
int ShareFriends(const char* address, const char* file, int commands, char** command) {
    namespace fr = larecomp::friends;
    id::SiteAddress site;
    if (!id::ParseSite(address, site)) return 2;
    fr::List list;
    list.Load(file);
    std::memcpy(list.self.data(), Player().pub, fr::kIdSize);
    list.my_code = fr::CodeFor(Player().pub, list.code_epoch);
    for (int i = 0; i < commands; ++i) std::printf("> %s\n", list.Run(command[i], id::NowUnix()).reply.c_str());
    fr::SiteShare share;
    const auto body = share.Tick(list, site, Player(), "Test Racer", true, id::NowUnix(), 1000);
    if (body) {
        const id::SiteReply reply = id::PostToSite(site, fr::kSiteFriendsPath, *body, fr::kSiteFriendsMostAnswer);
        std::vector<std::string> said;
        const auto wishes = share.Take(list, reply.status, reply.body, id::NowUnix(), 1000, said);
        fr::SiteShare::Apply(list, wishes, id::NowUnix(), said);
        std::printf("http=%ld state=%d wishes=%zu %s\n", reply.status, int(share.state()), wishes.size(), reply.why.c_str());
        for (const std::string& line : said) std::printf("said: %s\n", line.c_str());
    }
    std::printf("share=%d stopping=%d add=%s\n%s", list.share_site, list.site_stop, list.AddPolicy(), list.Describe(id::NowUnix()).c_str());
    return list.Save(file) ? 0 : 1;
}

}  // namespace

// The player's identity, as site_link.cpp asks for it.
namespace larecomp::identity {
bool KeyStored() { return true; }
bool RestartNeeded() { return false; }
KeyPair Keys() { return Player(); }
bool VerifiedTicket(Ticket& out) {
    out = MadeUpTicket();
    return g_verified;
}
}  // namespace larecomp::identity

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "pubkey") == 0) {
        std::printf("%s\n", id::ToHex(Master().pub, 32).c_str());
        return 0;
    }
    if (argc >= 4 && std::strcmp(argv[1], "friends") == 0) return ShareFriends(argv[2], argv[3], argc - 4, argv + 4);
    if (argc == 2) {
        larecomp::cvar::SetFlagByName("online_site", argv[1]);
        id::RequestSiteCode();
        const id::SiteLink link = Wait();
        std::printf("code=%s seconds=%d problem=%s\n", link.code.c_str(), link.seconds_left, link.problem.c_str());
        return link.code.empty() ? 1 : 0;
    }
    TestAddress();
    TestBody();
    TestAnswer();
    TestWrongClock();
    TestRequests();
    if (g_failures == 0) std::printf("site_link_test: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}

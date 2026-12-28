#pragma once
//
// What the game asks the website, and the reading of its answers. No SDK, no network:
// site_link.cpp sends it.
//
//   POST <site>/api/game/v1/code, text/plain, one key=value per line
//     op      link     a code that registers this player's name there
//             recover  a code that brings a name registered there to this PC
//             status   whether this name is registered there with this PC's key
//     nick  pubkey  time  salt  ticket (the master's, in hex; empty for recover)
//     sig = the player's signature over
//           LRID-site-v1|<site host>|<op>|<nick>|<pubkey>|<time>|<salt>|<ticket>
//   status=ok, code=XXXX-XXXX, expires_in=<seconds>; status=ok, linked=0 or 1; or another status.
//
// The site's name is signed, so the request is worth nothing on another site.
//

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>

#include "../protocol/identity_protocol.h"
#include "identity_net.h"  // SiteMoves

namespace larecomp::identity {

struct SiteAddress {
    bool secure = true;
    std::string host;       // to connect to
    uint16_t port = 443;
    std::string authority;  // as signed: the host, with the port of a local site
    std::string origin;     // scheme://authority
};

// "https://name", or "http://localhost:port" (127.0.0.1 too) for a site on this PC.
// Anything else is refused: the request never leaves this PC in the clear.
inline bool ParseSite(const std::string& text, SiteAddress& out) {
    SiteAddress a;
    std::string rest;
    if (text.rfind("https://", 0) == 0) {
        rest = text.substr(8);
        if (rest.empty() || rest.size() > 253) return false;
        for (char c : rest)
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-')) return false;
        a.host = rest;
    } else if (text.rfind("http://", 0) == 0) {
        rest = text.substr(7);
        const size_t colon = rest.find(':');
        if (colon == std::string::npos) return false;
        a.secure = false;
        a.host = rest.substr(0, colon);
        const std::string port = rest.substr(colon + 1);
        if (a.host != "localhost" && a.host != "127.0.0.1") return false;
        if (port.empty() || port.size() > 5 || port.find_first_not_of("0123456789") != std::string::npos) return false;
        const int n = std::atoi(port.c_str());
        if (n < 1 || n > 65535) return false;
        a.port = uint16_t(n);
    } else {
        return false;
    }
    a.authority = rest;
    a.origin = text;
    out = a;
    return true;
}

struct SiteQuestion {
    std::string op;      // link, recover, status
    std::string nick;
    std::string ticket;  // hex
};
inline SiteQuestion AskWithTicket(const char* op, const Ticket& ticket) {
    return {op, TicketNick(ticket), ToHex(reinterpret_cast<const uint8_t*>(&ticket), sizeof(ticket))};
}
inline SiteQuestion AskToRecover(const std::string& nick) { return {"recover", nick, ""}; }

inline std::string SiteLinkBody(const SiteAddress& site, const KeyPair& keys, const SiteQuestion& question, int64_t time,
                                const std::string& salt) {
    const std::string& nick = question.nick;
    const std::string pub = ToHex(keys.pub, sizeof(keys.pub));
    const std::string when = std::to_string(time);
    const std::string& ticket_hex = question.ticket;
    uint8_t sig[64];
    Sign(sig, keys, "LRID-site-v1|" + site.authority + "|" + question.op + "|" + nick + "|" + pub + "|" + when + "|" + salt + "|" +
                        ticket_hex);
    return "op=" + question.op + "\nnick=" + nick + "\npubkey=" + pub + "\ntime=" + when + "\nsalt=" + salt + "\nticket=" +
           ticket_hex + "\nsig=" + ToHex(sig, sizeof(sig)) + "\n";
}

struct SiteLinkAnswer {
    std::string code;      // empty when there is none
    int seconds = 0;       // how long the code works
    std::string problem;   // what to tell the player when there is no code
};

inline bool PlausibleSiteCode(const std::string& code) {
    if (code.size() != 9 || code[4] != '-') return false;
    for (size_t i = 0; i < code.size(); ++i) {
        const char c = code[i];
        if (i != 4 && !((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z'))) return false;
    }
    return true;
}

// The website's own time, when it refused the request because this PC's clock is wrong; else 0.
inline int64_t SiteTime(long http, const std::string& body) {
    std::map<std::string, std::string> f;
    ParseFields(body, f);
    return http != 0 && f["status"] == "bad_clock" ? ParseServerTime(f["server_time"]) : 0;
}

// Asks the website, signed with this PC's time `now`; a request refused because that clock is wrong is signed once
// more with the website's time (the signature names the website). `post` takes the body and returns something with
// `status` and `body`.
template <class Post>
auto PostSiteRequest(const SiteAddress& site, const KeyPair& keys, const SiteQuestion& question, int64_t now, Post post) {
    auto reply = post(SiteLinkBody(site, keys, question, now, NewSalt()));
    if (const int64_t site_time = SiteTime(reply.status, reply.body))
        reply = post(SiteLinkBody(site, keys, question, site_time, NewSalt()));
    return reply;
}

// `http` = 0 when the site did not answer. No text of the site's own reaches the screen
// but a code of the right shape.
inline SiteLinkAnswer ReadSiteLinkAnswer(long http, const std::string& body) {
    SiteLinkAnswer out;
    std::map<std::string, std::string> f;
    ParseFields(body, f);
    const std::string status = f["status"];
    if (http == 0) {
        out.problem = "The website did not answer. Check your internet connection and try again.";
    } else if (http == 429) {
        out.problem = "Too many codes asked for. Wait ten minutes and try again.";
    } else if (http == 404) {
        out.problem = "The website does not register names yet.";
    } else if (status == "bad_clock") {
        out.problem = "The clock of this PC is wrong. Set the date and time, then try again.";
    } else if (status == "not_owner") {
        out.problem = "The website could not confirm that this name is yours. Join an official server and try again.";
    } else if (status == "not_linked") {
        out.problem = "This name is not linked to a Discord account, so only its recovery code or a backup file can bring "
                      "it back.";
    } else if (status == "not_available") {
        out.problem = "The website does not recover names yet.";
    } else if (http == 200 && status == "ok" && PlausibleSiteCode(f["code"])) {
        const int seconds = std::atoi(f["expires_in"].c_str());
        if (seconds > 0 && seconds <= 3600) {
            out.code = f["code"];
            out.seconds = seconds;
        }
    }
    if (out.code.empty() && out.problem.empty()) out.problem = "The website refused the request. Try again later.";
    return out;
}

enum class SiteLinked { kUnknown, kNo, kYes };

// The answer to "status". A website from before this question, or one that recovers no names, leaves it unknown.
inline SiteLinked ReadSiteLinked(long http, const std::string& body) {
    std::map<std::string, std::string> f;
    ParseFields(body, f);
    if (http != 200 || f["status"] != "ok" || f["recover"] != "1") return SiteLinked::kUnknown;
    if (f["linked"] == "1") return SiteLinked::kYes;
    return f["linked"] == "0" ? SiteLinked::kNo : SiteLinked::kUnknown;
}

// When the game may ask the website about the name at all: never before the player asked for a code on this PC, or
// allowed the website to move the name (SiteMoves), which only a link does. 0 = not now.
//   asked      a code was given out and what became of it is not settled
//   code_live  that code still works, so the player may be typing it right now
inline std::chrono::seconds SiteAskGap(bool asked, bool code_live, SiteMoves moves) {
    if (asked && code_live) return std::chrono::seconds(30);
    if (moves == SiteMoves::kAllowed) return std::chrono::hours(6);
    if (asked && moves == SiteMoves::kOpen) return std::chrono::minutes(10);
    return std::chrono::seconds(0);
}

// What an answer of the website leads to.
struct SiteStep {
    bool asked;      // the new value
    int moves = 0;   // 1: allow the website to move the name, -1: take that back
};
inline SiteStep AfterSiteAnswer(bool asked, bool code_live, SiteMoves moves, SiteLinked answer) {
    if (answer == SiteLinked::kYes) {
        if (moves == SiteMoves::kAllowed) return {false};
        return {asked, moves == SiteMoves::kOpen ? 1 : 0};
    }
    if (answer == SiteLinked::kNo) return {asked && code_live, moves == SiteMoves::kAllowed ? -1 : 0};
    return {asked};
}

}  // namespace larecomp::identity

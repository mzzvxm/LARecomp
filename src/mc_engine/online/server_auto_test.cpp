// AUTO's choice between the two official servers (server_auto.h). No network.
//   cmake --build <build dir> --target larecomp_server_auto_test, then run it (exit 0 = passed).
#include <cstdio>
#include <optional>
#include <string>

#include "server_auto.h"

namespace au = larecomp::server_auto;
using au::Side;

namespace {

int g_checks = 0, g_failed = 0;
void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) std::printf("FAIL: %s\n", what), ++g_failed;
}

au::Answer At(int ping) { return {true, ping, true, 10}; }

void Picks() {
    Check(au::Pick(At(150), At(40), Side::kUs) == Side::kEurope, "a much closer server is picked");
    Check(au::Pick(At(40), At(150), Side::kUs) == Side::kUs, "the default when it is closer");
    Check(au::Pick(At(100), At(100), Side::kUs) == Side::kUs, "the default on a tie");
    Check(au::Pick(At(100), At(71), Side::kUs) == Side::kUs, "29 ms closer is not enough to leave");
    Check(au::Pick(At(100), At(70), Side::kUs) == Side::kEurope, "30 ms closer is");
    Check(au::Pick(At(100), At(85), Side::kEurope) == Side::kEurope, "15 ms closer is enough to stay");
    Check(au::Pick(At(100), At(86), Side::kEurope) == Side::kUs, "14 ms is not");
}

void Unusable() {
    const au::Answer none;
    Check(au::Pick(At(300), none, Side::kEurope) == Side::kUs, "no answer: the other");
    Check(au::Pick(none, At(300), Side::kUs) == Side::kEurope, "no answer from the default: the other");
    Check(au::Pick(none, none, Side::kEurope) == Side::kUs, "neither answers: the default");
    Check(au::Pick(At(100), {true, 20, false, 0}, Side::kUs) == Side::kUs, "a server that refuses this version");
    Check(au::Pick({true, 20, false, 0}, At(100), Side::kUs) == Side::kEurope, "and the default refusing it");
    Check(au::Pick(At(200), {true, 20, true, au::kFullPlayers}, Side::kUs) == Side::kUs, "a full server");
    Check(au::Pick(At(200), {true, -1, true, 0}, Side::kUs) == Side::kUs, "a ping that is not known");
    Check(au::BestPing({-1, 80, 60}) == 60 && au::BestPing({-1, -1}) == -1 && au::BestPing({}) == -1, "the best try");
}

void Who() {
    const std::optional<std::string> nothing;
    Check(au::Applies({}, nothing, 0), "nothing saved");
    Check(au::Applies({}, "play.larecomp.com", 443), "the default saved by name");
    Check(au::Applies({}, "62.83.162.74", 443), "and by the former number");
    Check(!au::Applies({}, "eu.larecomp.com", 443), "a player who saved the European server chose it");
    Check(!au::Applies({}, "play.larecomp.com", 31000), "another port is another server");
    Check(!au::Applies({}, "example.com", 443), "a private server");
    Check(!au::Applies({}, "", 443), "a blank line is not the default");
    Check(!au::Applies(false, nothing, 0), "switched off stays off");
    Check(au::Applies(true, nothing, 0) && au::Applies(true, "play.larecomp.com", 443), "switched on by the player");
    Check(!au::Applies(true, "example.com", 443) && !au::Applies(true, "eu.larecomp.com", 443),
          "a server saved after that is the choice");
}

au::Answer With(int players) { return {true, 90, true, players}; }

void QuickMatch() {
    const std::optional<Side> us = Side::kUs, europe = Side::kEurope;
    Check(au::OfficialSide("play.larecomp.com", 443) == us && au::OfficialSide("62.83.162.74", 443) == us,
          "the default server, by either spelling");
    Check(au::OfficialSide("EU.larecomp.com", 443) == europe, "the European server by name");
    Check(!au::OfficialSide("example.com", 443) && !au::OfficialSide("play.larecomp.com", 31000),
          "any other server");

    Check(au::QuickMatchMove(us, With(1), true, With(5), false) == europe, "alone here: the other server");
    Check(au::QuickMatchMove(europe, With(1), true, With(5), false) == us, "in both directions");
    Check(au::QuickMatchMove(us, With(0), false, With(1), false) == europe, "not connected yet and nobody here");
    Check(!au::QuickMatchMove(us, With(2), true, With(30), false), "somebody else is here");
    Check(!au::QuickMatchMove(us, With(1), false, With(30), false), "one player here who is not this one");
    Check(!au::QuickMatchMove(us, With(1), true, With(0), false), "nobody there either");
    Check(!au::QuickMatchMove(us, With(1), true, With(5), true), "never in a session");
    Check(!au::QuickMatchMove(std::nullopt, With(0), false, With(5), false), "never off a server of one's own");
    Check(!au::QuickMatchMove(us, {}, true, With(5), false), "an unknown count here");
    Check(!au::QuickMatchMove(us, With(1), true, {}, false), "no answer there");
    Check(!au::QuickMatchMove(us, With(1), true, {true, 90, false, 5}, false), "a server that refuses this version");
}

void Wait() {
    Check(au::WaitLeftMs(0) == 1000 && au::WaitLeftMs(400) == 600, "the rest of a second");
    Check(au::WaitLeftMs(1000) == 0 && au::WaitLeftMs(5000) == 0, "nothing after it");
    Check(au::WaitLeftMs(-5) == 1000, "never more than a second");
    Check(au::HostOf(Side::kUs) == "play.larecomp.com" && au::HostOf(Side::kEurope) == "eu.larecomp.com",
          "the two names");
    larecomp::server_alias::SetPairForTests("us.test", "127.0.0.1");
    Check(larecomp::server_alias::EuropeName().empty() && !au::OfficialSide("eu.larecomp.com", 443),
          "a test pair has no second server until it is given one");
    larecomp::server_alias::SetEuropeForTests("127.0.0.2");
    Check(au::OfficialSide("127.0.0.2", 443) == std::optional<Side>(Side::kEurope) &&
              au::AddressOf(Side::kUs) == "us.test:443",
          "the test pair");
    larecomp::server_alias::SetPairForTests(larecomp::server_alias::kName, larecomp::server_alias::kBuiltInAddress);
    Check(larecomp::server_alias::EuropeName() == "eu.larecomp.com", "and back");
}

void TestServers() {
    namespace sa = larecomp::server_alias;
    Check(!sa::UseTestServers("192.168.1.2", "127.0.0.2") && !sa::UseTestServers("127.0.0.1", "eu.larecomp.com"),
          "only this machine stands in for the official servers");
    Check(sa::UseTestServers("127.0.0.1", "127.0.0.2"), "two loopback addresses do");
    for (const char* saved : {sa::kBuiltInAddress, "official.test"})
        Check(sa::DialHost(saved) == "127.0.0.1", "the game's default setting is the first of them");
    Check(au::HostOf(Side::kEurope) == "127.0.0.2", "and Europe is the second");
}

}  // namespace

int main() {
    Picks();
    Unusable();
    Who();
    QuickMatch();
    Wait();
    TestServers();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

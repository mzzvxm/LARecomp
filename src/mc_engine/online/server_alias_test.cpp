// The official server's two spellings are one server, and nothing waits for the look-up of its name.
//   cmake --build <build dir> --target larecomp_server_alias_test, then run it (exit 0 = passed).
#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "rate_my_ride/rmr_target.h"
#include "server_alias.h"
#include "server_browser/join_server_core.h"

namespace alias = larecomp::server_alias;

namespace {

int g_checks = 0, g_failed = 0;
void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) std::printf("FAIL: %s\n", what), ++g_failed;
}

void Spellings() {
    Check(alias::ShownAddress("62.83.162.74:443") == "play.larecomp.com:443", "old address is shown as the name");
    Check(alias::ShownAddress("PLAY.LaRecomp.COM:443") == "play.larecomp.com:443", "the name in upper case");
    Check(alias::ShownAddress("62.83.162.74") == "play.larecomp.com", "without a port");
    Check(alias::ShownAddress("62.83.162.74:31000") == "play.larecomp.com:31000", "another port stays another port");
    Check(alias::ShownAddress("62.83.162.75:443") == "62.83.162.75:443", "another address is another server");
    Check(alias::ShownAddress("example.com:443") == "example.com:443", "another name is left alone");
    Check(alias::ShownAddress("").empty(), "empty stays empty");
    Check(alias::DialAddress("play.larecomp.com:443") == "62.83.235.134:443", "the client is given the number");
    Check(alias::DialAddress("62.83.162.74:443") == "62.83.235.134:443", "a saved old address dials the server, not the old number");
    Check(alias::ShownAddress("62.83.235.134:443") == "play.larecomp.com:443", "the number is shown as the name");
    Check(alias::ShownAddress("eu.larecomp.com:443") == "eu.larecomp.com:443", "the European relay is another server");
    Check(alias::DialAddress("eu.larecomp.com:443") == "eu.larecomp.com:443", "and is left to the client");
    Check(alias::DialAddress("example.com:443") == "example.com:443", "a typed name is left to the client");

    namespace js = larecomp::browser::joinserver;
    const js::ParseResult by_number = js::Parse("62.83.162.74:443");
    const js::ParseResult by_name = js::Parse("Play.larecomp.com:443,race");
    Check(by_number.ok && by_name.ok, "--join_server takes either");
    Check(by_number.target.Address() == "play.larecomp.com:443" &&
              by_name.target.Address() == "play.larecomp.com:443",
          "--join_server with either is the one server");

    const auto rmr = rmr::client::ResolveTargetRule("", 0, true, "62.83.162.74:443");
    Check(rmr.remote && rmr.host == "play.larecomp.com", "Rate My Ride follows the relay by name");
}

std::vector<std::string> Addresses(std::initializer_list<const char*> list) {
    return std::vector<std::string>(list.begin(), list.end());
}

void Reset() { alias::SetPairForTests(alias::kName, alias::kBuiltInAddress); }

// Waits up to `ms` for `done`.
bool Wait(const std::atomic<bool>& done, int ms) {
    for (int i = 0; i < ms / 10 && !done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return done;
}

void Lookups() {
    Reset();
    Check(!alias::Adopt({}), "a failed look-up changes nothing");
    Check(alias::DialHost(alias::kName) == alias::kBuiltInAddress, "and the built-in address stays");
    Check(alias::Adopt(Addresses({alias::kFormerAddress})) && alias::DialHost(alias::kName) == alias::kFormerAddress,
          "the name has the last word, even with the former number");
    Check(alias::ShownAddress(std::string(alias::kFormerAddress) + ":443") == "play.larecomp.com:443",
          "which is still the official server");
    Check(alias::DialAddress("play.larecomp.com:443") == std::string(alias::kFormerAddress) + ":443",
          "and the client is given it");
    Reset();
    Check(!alias::Adopt(Addresses({"203.0.113.9", alias::kBuiltInAddress})), "the address in use among the answers stays");
    Check(alias::Adopt(Addresses({"203.0.113.9"})), "another address is taken");
    Check(alias::DialHost(alias::kName) == "203.0.113.9", "the client is given the new one");
    Check(alias::DialAddress("62.83.162.74:443") == "203.0.113.9:443", "the old number follows the server");
    Check(alias::ShownAddress("203.0.113.9:443") == "play.larecomp.com:443", "the new number is the same server");
    Reset();
    Check(alias::Adopt(Addresses({alias::kFormerAddress, "203.0.113.9"})) &&
              alias::DialHost(alias::kName) == alias::kFormerAddress,
          "the first answer is taken, the former number like any other");
    alias::SetPairForTests("official.invalid", "127.0.0.9");
    Check(!alias::IsOfficial(alias::kFormerAddress), "a test pair has no former address");
    Reset();
    Check(alias::IsOfficial(alias::kFormerAddress), "and the official pair has it back");

    for (const char* useless : {"0.0.0.0", "127.0.0.1", "10.1.2.3", "172.16.0.1", "172.31.255.1", "192.168.1.1",
                                "169.254.3.4", "100.64.0.1", "224.0.0.1"})
        Check(!alias::Adopt(Addresses({useless})), "an address no public server has is not taken");
    Check(alias::DialHost(alias::kName) == alias::kBuiltInAddress, "the built-in address stays");
    Check(alias::Adopt(Addresses({"0.0.0.0", "172.32.0.1"})) && alias::DialHost(alias::kName) == "172.32.0.1",
          "the first usable answer is taken");
    Reset();

    // An answer after 5 seconds: the caller goes on at once, with the built-in address until then.
    auto done = std::make_shared<std::atomic<bool>>(false);
    auto asked = std::make_shared<std::string>();
    const auto start = std::chrono::steady_clock::now();
    alias::StartLookup(
        [asked](const std::string& name) {
            *asked = name;
            std::this_thread::sleep_for(std::chrono::seconds(5));
            return Addresses({"203.0.113.7"});
        },
        [done] { *done = true; });
    const std::string meanwhile = alias::DialHost(alias::kName);
    Check(std::chrono::steady_clock::now() - start < std::chrono::seconds(1), "starting the look-up waits for nothing");
    Check(meanwhile == alias::kBuiltInAddress, "the built-in address while the look-up is out");
    Check(Wait(*done, 8000), "the late answer arrives and is told");
    Check(*asked == alias::kName, "the official name was asked");
    Check(alias::DialHost(alias::kName) == "203.0.113.7", "the late answer is used");
    Reset();

    auto returned = std::make_shared<std::atomic<bool>>(false);
    auto moved = std::make_shared<std::atomic<bool>>(false);
    alias::StartLookup(
        [returned](const std::string&) {
            *returned = true;
            return std::vector<std::string>();
        },
        [moved] { *moved = true; });
    Check(Wait(*returned, 2000), "the failing look-up ran");
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    Check(!*moved && alias::DialHost(alias::kName) == alias::kBuiltInAddress, "a failure tells nobody");
}

// The host a connection is opened to, in the game and in a program that did not look the name up at its start.
void Connecting() {
    using std::chrono::milliseconds;
    const auto fails = [](const std::string&) { return std::vector<std::string>(); };
    Reset();
    Check(alias::ConnectHost(alias::kName, fails, milliseconds(200)) == alias::kBuiltInAddress,
          "a look-up that fails: the built-in number");
    Check(alias::ConnectHost("example.com", fails, milliseconds(200)) == "example.com", "another name is left alone");
    Check(alias::ConnectHost("203.0.113.1", fails, milliseconds(200)) == "203.0.113.1", "a number is left alone");
    Reset();
    Check(alias::ConnectHost(alias::kName, [](const std::string&) { return Addresses({"0.0.0.0"}); }, milliseconds(200)) ==
              alias::kBuiltInAddress,
          "a useless answer: the built-in number");
    Reset();
    Check(alias::ConnectHost(alias::kName, [](const std::string&) { return Addresses({"203.0.113.5"}); },
                             milliseconds(2000)) == "203.0.113.5",
          "the name is asked first");
    Reset();
    const auto start = std::chrono::steady_clock::now();
    const std::string slow = alias::ConnectHost(
        alias::kName,
        [](const std::string&) {
            std::this_thread::sleep_for(std::chrono::seconds(5));
            return Addresses({"203.0.113.5"});
        },
        milliseconds(300));
    Check(slow == alias::kBuiltInAddress && std::chrono::steady_clock::now() - start < std::chrono::seconds(2),
          "a slow look-up costs its limit and no more");
    Reset();
    alias::LookedUpAtStart();
    bool asked = false;
    Check(alias::ConnectHost(
              alias::kName,
              [&asked](const std::string&) {
                  asked = true;
                  return std::vector<std::string>();
              },
              milliseconds(2000)) == alias::kBuiltInAddress &&
              !asked,
          "the game waits for nothing");
    Reset();
}

}  // namespace

int main() {
    Connecting();
    Spellings();
    Lookups();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

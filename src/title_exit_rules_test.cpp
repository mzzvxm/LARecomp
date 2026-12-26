#include "title_exit_rules.h"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using larecomp::titleexit::Action;
using larecomp::titleexit::Decide;
using larecomp::titleexit::IsFlag;

#define CHECK(x)                                                   \
  do {                                                             \
    if (!(x)) {                                                    \
      std::fprintf(stderr, "failed at line %d: %s\n", __LINE__, #x); \
      return 1;                                                    \
    }                                                              \
  } while (0)

int main() {
  // The game's own request calls for a restart; the window does not change the rule.
  CHECK(Decide(true, false, true, false) == Action::kRestart);
  CHECK(Decide(true, false, false, false) == Action::kRestart);
  // A game that was started that way does not do it a second time.
  CHECK(Decide(true, false, true, true) == Action::kRefuse);
  CHECK(Decide(true, false, false, true) == Action::kRefuse);
  // A close that is already under way stays a close.
  CHECK(Decide(true, true, true, false) == Action::kClose);
  CHECK(Decide(false, true, true, false) == Action::kClose);
  // Any other end of the game is put to the player, also after a restart.
  CHECK(Decide(false, false, true, false) == Action::kAsk);
  CHECK(Decide(false, false, true, true) == Action::kAsk);
  CHECK(Decide(false, false, false, false) == Action::kClose);

  CHECK(IsFlag(larecomp::titleexit::kFlag));
  CHECK(IsFlag("--larecomp_title_restart"));
  CHECK(!IsFlag("--larecomp_title_restart_extra=1"));
  CHECK(!IsFlag("--larecomp_restart_wait_pid=1:2"));
  CHECK(!IsFlag("larecomp_title_restart=1"));
  CHECK(!IsFlag(""));
  // A restart keeps the program and the player's options, adds the option only when the game asked, and never twice.
  using larecomp::titleexit::RestartArguments;
  const std::string flag(larecomp::titleexit::kFlag);
  const std::vector<std::string> first = {"larecomp", "--user_data_root=C:/My Saves", "--vsync=false"};
  const std::vector<std::string> again = RestartArguments(first, true);
  CHECK((again == std::vector<std::string>{first[0], first[1], first[2], flag}));
  CHECK(RestartArguments(again, true) == again);
  CHECK(RestartArguments(again, false) == first);  // RESTART GAME by hand: the game may ask once more

  // The event reaches the app only while nothing replaces the SDK's listener: TitleRuntime holds one, and 1.0.4 registered a second
  // one, so the game's request went nowhere and the window stayed up.
  std::ifstream app(LARECOMP_APP_SOURCE, std::ios::binary);
  const std::string source((std::istreambuf_iterator<char>(app)), std::istreambuf_iterator<char>());
  CHECK(source.find("LarecompApp::OnTitleExit(") != std::string::npos);
  CHECK(source.find(".OnTitleExit(") == std::string::npos && source.find("->OnTitleExit(") == std::string::npos);
  // The freeze watch ends with the game, or it reports a stall behind the prompt.
  const size_t handler = source.find("void LarecompApp::OnTitleExit(");
  const size_t handler_end = source.find("TitleApp::OnTitleExit(reason);", handler);
  CHECK(handler != std::string::npos && handler_end != std::string::npos);
  CHECK(source.substr(handler, handler_end - handler).find("StopFreezeWatchdog();") != std::string::npos);
  return 0;
}

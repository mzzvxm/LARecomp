#pragma once

// What the app does when the game ends by itself (LarecompApp::OnTitleExit). No SDK here: title_exit_rules_test.cpp checks it.
//
// The game asks to be started again (XamLoaderLaunchTitle) to fit in added content: after PRESS START, when a package's description
// asks for it. It hands itself launch data that tells the next boot to mount the content before the title screen, so it does not ask
// again. Should that data be lost, it would ask on every start, so a game that was itself started by such a request does not do it a
// second time: the player starts it by hand.

#include <string>
#include <string_view>
#include <vector>

namespace larecomp::titleexit {

// The option a game started again at its own request carries on its command line. It is not a setting (settings/cli_rules.h).
inline constexpr std::string_view kFlagName = "larecomp_title_restart";
inline constexpr std::string_view kFlag = "--larecomp_title_restart=1";

enum class Action {
  kRestart,  // start the game again, as RESTART GAME does
  kRefuse,   // say why it is not started again, then close
  kAsk,      // the game closed by itself: offer to start it again or to leave
  kClose,    // nobody to ask: close
};

constexpr Action Decide(bool asked_to_restart, bool closing, bool has_window, bool restarted_by_game) {
  if (closing) return Action::kClose;
  if (asked_to_restart) return restarted_by_game ? Action::kRefuse : Action::kRestart;
  return has_window ? Action::kAsk : Action::kClose;
}

// Whether a command line argument is the option above, with any value: every restart drops the old one and adds it only when the game
// asked for this restart.
constexpr bool IsFlag(std::string_view argument) {
  return argument.size() >= kFlagName.size() + 2 && argument.starts_with("--") && argument.substr(2, kFlagName.size()) == kFlagName &&
         (argument.size() == kFlagName.size() + 2 || argument[kFlagName.size() + 2] == '=');
}

// The arguments a game is started again with (the platform adds its own handoff token): the program's name and the player's options
// as they were, without an older copy of the option above, and with it when the game asked.
inline std::vector<std::string> RestartArguments(const std::vector<std::string>& args, bool by_game) {
  std::vector<std::string> result;
  for (std::size_t i = 0; i < args.size(); ++i) {
    if (i == 0 || !IsFlag(args[i])) result.push_back(args[i]);
  }
  if (by_game) result.emplace_back(kFlag);
  return result;
}

}  // namespace larecomp::titleexit

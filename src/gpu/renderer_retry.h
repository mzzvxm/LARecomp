#pragma once
// ===========================================================================
// The way back from the compatibility renderer: one try of the normal renderer after an update
// ===========================================================================
// A player on the compatibility renderer (renderer_fallback.h) gets the normal renderer tried once by every new build, since an update may
// have fixed what sent them there. The try takes the gpu.driver line out of larecomp.toml and writes down, before anything else, that this
// build is trying. A start that presents its frames ends the try. A try that is still written down at the next start never got there (the
// renderer refused, or the game crashed, was ended from outside or hung): the line goes back and stays until the next build. So a crash at
// any point costs one start at most. A player who closes the game before the frames says nothing about the renderer: the next start tries
// again, up to kStartsPerBuild starts of one build, and then the line goes back.
//
// What is written down lives in renderer_retry.txt beside larecomp.toml, one line: state, build, driver, starts, separated by tabs.
// Standard library and the profile store only (it writes larecomp.toml): gpu/renderer_choice_test.cpp runs every order of events.

#include <array>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "profile/larecomp_profile_store.h"
#include "renderer_choice.h"

namespace mcla::gpu::retry {

inline constexpr std::string_view kRecordName = "renderer_retry.txt";
// How many starts of one build may try the normal renderer when the player keeps closing the game before it gets going.
inline constexpr int kStartsPerBuild = 3;

enum class State {
  kNone,    // no record: a choice without one is taken for an older build's
  kTrying,  // `build` took the line out to try the normal renderer and has not presented its frames yet
  kStayed,  // `build` uses the compatibility renderer: it failed to start the normal one, or the player took a box's offer
  kPicked,  // picked on the debug menu's RENDERER row: left alone, whatever the build
  kClosed,  // the player closed the game during `build`'s try, before the frames: nothing is known yet
};

struct Record {
  State state = State::kNone;
  std::string build;
  std::string driver;  // the compatibility renderer's gpu.driver value
  int starts = 0;      // of `build`'s try, while one is under way
  bool operator==(const Record&) const = default;
};

enum class Step {
  kNothing,  // the file stays as it is
  kTry,      // take the line out of larecomp.toml: this start tries the normal renderer
  kGoBack,   // the try never got going: put the line back
};

struct Decision {
  Step step = Step::kNothing;
  Record record;  // what is written down after it (kNone: nothing)
};

// `file_driver` is the compatibility renderer larecomp.toml picks, empty when it picks none. `launch_sets` is a command line option or an
// environment variable that sets gpu.driver: they beat the file, so nothing is touched.
inline Decision Decide(const Record& record, std::string_view build, std::string_view file_driver, bool launch_sets) {
  if (launch_sets) {
    return {Step::kNothing, record};
  }
  const bool compat = !file_driver.empty();
  const Record stayed{State::kStayed, std::string(build), std::string(file_driver)};
  const Record first{State::kTrying, std::string(build), std::string(file_driver), 1};
  if (record.state == State::kPicked) {
    return {Step::kNothing, compat ? record : Record{}};
  }
  if (record.state == State::kTrying || record.state == State::kClosed) {
    if (compat) {  // the line is back (typed again, or it never went): for this build that is the choice
      return record.build == build ? Decision{Step::kNothing, stayed} : Decision{Step::kTry, first};
    }
    if (record.build != build) {  // updated in between: the new build has its own try
      return {Step::kNothing, {State::kTrying, std::string(build), record.driver, 1}};
    }
    if (record.state == State::kClosed && record.starts < kStartsPerBuild) {
      return {Step::kNothing, {State::kTrying, record.build, record.driver, record.starts + 1}};
    }
    return {Step::kGoBack, {State::kStayed, record.build, record.driver}};
  }
  if (!compat) {
    return {Step::kNothing, {}};
  }
  if (record.state == State::kStayed && record.build == build) {
    return {Step::kNothing, record};
  }
  return {Step::kTry, first};
}

inline constexpr std::array<std::string_view, 5> kStateNames = {"none", "trying", "stayed", "picked", "closed"};

inline std::filesystem::path RecordFileFor(const std::filesystem::path& config) {
  return config.parent_path() / std::string(kRecordName);
}

inline Record Read(const std::filesystem::path& config) {
  std::ifstream in(RecordFileFor(config), std::ios::binary);
  std::string line;
  if (!in || !std::getline(in, line)) {
    return {};
  }
  while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
    line.pop_back();
  }
  const size_t first = line.find('\t');
  const size_t second = first == std::string::npos ? std::string::npos : line.find('\t', first + 1);
  const size_t third = second == std::string::npos ? std::string::npos : line.find('\t', second + 1);
  if (third == std::string::npos) {
    return {};
  }
  int starts = 0;
  std::from_chars(line.data() + third + 1, line.data() + line.size(), starts);
  for (size_t i = 1; i < kStateNames.size(); ++i) {
    if (std::string_view(line).substr(0, first) == kStateNames[i]) {
      return {static_cast<State>(i), line.substr(first + 1, second - first - 1), line.substr(second + 1, third - second - 1), starts};
    }
  }
  return {};
}

inline bool Write(const std::filesystem::path& config, const Record& record) {
  const std::filesystem::path file = RecordFileFor(config);
  if (record.state == State::kNone) {
    std::error_code ec;
    std::filesystem::remove(file, ec);
    return !ec;
  }
  std::ofstream out(file, std::ios::binary | std::ios::trunc);
  out << kStateNames[static_cast<size_t>(record.state)] << '\t' << record.build << '\t' << record.driver << '\t' << record.starts << '\n';
  out.flush();
  return static_cast<bool>(out);
}

// Takes the renderer choice out of larecomp.toml, leaving every other byte alone: gpu.driver (at the top or as `driver` under [gpu]) and
// the two switches of an old file that mean the same.
inline bool RemoveChoice(const std::filesystem::path& config) {
  return larecomp::profiles::EditConfig(
      config, {{"gpu.driver", std::nullopt}, {"mcla_gpu", std::nullopt}, {"mcla_native_gfx_nocp", std::nullopt}});
}

inline bool WriteChoice(const std::filesystem::path& config, std::string_view driver) {
  return larecomp::profiles::EditConfig(config, {{"gpu.driver", "\"" + std::string(driver) + "\""}});
}

// Reads the compatibility renderer larecomp.toml picks ("" for none): settings/larecomp_settings.h FileCompatibilityDriver.
using ReadDriver = std::function<std::string(const std::filesystem::path&)>;

struct Outcome {
  Step step = Step::kNothing;  // what was done to larecomp.toml
  bool failed = false;         // it should have been done and a file could not be written
  Record record;
};

// At the start, before anything reads larecomp.toml.
inline Outcome AtStart(const std::filesystem::path& config, std::string_view build, bool launch_sets, const ReadDriver& read_driver) {
  const Record before = Read(config);
  const Decision decision = Decide(before, build, read_driver(config), launch_sets);
  Outcome outcome{decision.step, false, decision.record};
  switch (decision.step) {
    case Step::kTry:
      // Written down first: without that, a try that crashes would be made again at every start.
      if (!Write(config, decision.record)) {
        return {Step::kNothing, true, before};
      }
      if (!RemoveChoice(config) || !read_driver(config).empty()) {
        outcome = {Step::kNothing, true, {State::kStayed, std::string(build), decision.record.driver}};
        Write(config, outcome.record);
      }
      break;
    case Step::kGoBack:
      // The line first: until the record changes, the next start would still go back.
      if (!WriteChoice(config, decision.record.driver)) {
        return {Step::kNothing, true, before};
      }
      Write(config, decision.record);
      break;
    case Step::kNothing:
      if (!(decision.record == before) && !Write(config, decision.record) && decision.record.state == State::kTrying) {
        // Another start of a try that cannot be counted: a crash in it would be tried again for ever.
        const bool written = WriteChoice(config, decision.record.driver);
        return {written ? Step::kGoBack : Step::kNothing, true, before};
      }
      break;
  }
  return outcome;
}

// The normal renderer presented its frames: a try has worked.
inline void Presented(const std::filesystem::path& config) {
  if (Read(config).state == State::kTrying) {
    Write(config, {});
  }
}

// The game is closing because the player asked for it. A try still under way stays undecided. False when there is none.
inline bool Closed(const std::filesystem::path& config) {
  Record record = Read(config);
  if (record.state != State::kTrying) {
    return false;
  }
  record.state = State::kClosed;
  return Write(config, record);
}

// The game wrote a compatibility renderer into larecomp.toml for a box the player answered, or for a try that failed.
inline void Stayed(const std::filesystem::path& config, std::string_view driver, std::string_view build) {
  Write(config, {State::kStayed, std::string(build), std::string(driver)});
}

// The debug menu's RENDERER row saved `driver`.
inline void Picked(const std::filesystem::path& config, std::string_view driver, std::string_view build) {
  if (RendererChoiceOf(driver) == RendererChoice::kXenia) {
    Write(config, {State::kPicked, std::string(build), std::string(driver)});
  } else {
    Write(config, {});
  }
}

// The player asked for the normal renderer. False when larecomp.toml still picks the other one.
inline bool BackToNormal(const std::filesystem::path& config, const ReadDriver& read_driver) {
  if (!RemoveChoice(config) || !read_driver(config).empty()) {
    return false;
  }
  Write(config, {});
  return true;
}

}  // namespace mcla::gpu::retry

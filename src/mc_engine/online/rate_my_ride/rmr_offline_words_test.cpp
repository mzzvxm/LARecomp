// When Rate My Ride's "empty" text is replaced, and that the words fit the dialog.
#include "rmr_offline_words.h"

#include <cstdio>
#include <cstring>
#include <string_view>

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("FAIL: %s\n", what);
  }
}

}  // namespace

int main() {
  using namespace rmr::offline_words;
  constexpr uint32_t kEmpty = 11, kOwn = 22, kOther = 33;
  const auto read = [](uint32_t asked, bool ready, bool online, std::string_view server) {
    return LookupKey(asked, kEmpty, kOwn, ready, online, server);
  };

  Check(read(kEmpty, true, false, "") == kOwn, "offline reads our words");
  Check(read(kEmpty, true, false, "friend.example:31002") == kOwn, "offline with a named server too");
  Check(read(kEmpty, true, true, "") == kEmpty, "online, an empty official server keeps the game's words");
  Check(read(kEmpty, true, true, "friend.example") == kEmpty, "online, an empty friend's server keeps them");
  Check(read(kEmpty, true, false, "local") == kEmpty, "a chosen local list keeps them");
  Check(read(kEmpty, false, false, "") == kEmpty, "nothing changes before the words are in the table");
  Check(read(kOther, true, false, "") == kOther, "other texts are untouched");

  Check(std::strlen(kWords) <= 131, "the words fit the string table's 132-byte buffer");
  int lines = 0;
  for (std::string_view rest = kWords; !rest.empty();) {
    const size_t end = rest.find('\n');
    const std::string_view line = rest.substr(0, end);
    Check(!line.empty() && line.size() <= 36, "a dialog line holds 36 characters");
    ++lines;
    rest.remove_prefix(end == std::string_view::npos ? rest.size() : end + 1);
  }
  Check(lines == 4, "four lines");

  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures ? 1 : 0;
}

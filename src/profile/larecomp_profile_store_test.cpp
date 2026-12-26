// Host test: listing saves under folders that are hard to read must not end the program.
//   cmake --build <build dir> --target larecomp_profile_store_test, then run it (exit 0 = passed).
// It makes and removes its own folder under the current one.
#include "larecomp_profile_store.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <system_error>

namespace pf = larecomp::profiles;
namespace fs = std::filesystem;

static int g_failures = 0;
#define CHECK(x) \
  do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); ++g_failures; } } while (0)

static std::string Keep(std::string_view s) { return std::string(s); }

static void Save(const fs::path& root, const fs::path& name) {
  const fs::path package = root / name / "545407F2" / "00000001" / "slot";
  fs::create_directories(package);
  std::ofstream(package / "data") << 'x';
}

static void Run(const fs::path& base) {
  // Letters of several scripts, in the root and in a save's name.
  const fs::path root = base / u8"Kullan\u0131c\u0131 \u015f\u011f \u0645\u0631\u062d\u0628\u0627 \u6c49";
  Save(root, u8"\u015e\u00fckr\u00fc");
  Save(root, "Player");
  std::vector<std::string> problems;
  CHECK(pf::Enumerate(root, &Keep, &problems).size() == 2);
  CHECK(problems.empty());
  CHECK(pf::DisplayPath(root).size() > 10);

  // No folder at all is an empty list, not a problem; a file in its place is said.
  CHECK(pf::Enumerate(base / "none", &Keep, &problems).empty());
  CHECK(problems.empty());
  std::ofstream(base / "a-file") << 'x';
  CHECK(pf::Enumerate(base / "a-file", &Keep, &problems).empty());
  CHECK(pf::ReadMarker(base / "a-file").empty());

#if defined(_WIN32)
  // A name that is no valid UTF-16 costs that folder only, and is said.
  problems.clear();
  Save(root, fs::path(std::wstring(L"bad\xD800name")));
  CHECK(pf::Enumerate(root, &Keep, &problems).size() == 2);
  CHECK(problems.size() == 1);
  CHECK(pf::DisplayPath(fs::path(std::wstring(L"\xD800"))) == "(a name that cannot be shown)");

  // A junction whose target is gone.
  fs::create_directories(base / "target");
  const std::wstring make = L"cmd /c mklink /J \"" + (root / "gone").wstring() + L"\" \"" +
                            (base / "target").wstring() + L"\" >nul";
  if (_wsystem(make.c_str()) == 0) {
    fs::remove(base / "target");
    CHECK(pf::Enumerate(root, &Keep).size() == 2);
  }
#endif

  // A very long path.
  fs::path deep = base;
  std::error_code ec;
  for (int i = 0; i < 12; ++i) deep /= std::string(40, 'd');
  fs::create_directories(deep, ec);
  CHECK(pf::Enumerate(deep, &Keep).empty());

  // A name cut in the middle of a letter keeps the whole letters only.
  CHECK(pf::WholeCharacters("ab\xC5") == "ab");
  CHECK(pf::WholeCharacters("ab\xC5\x9F") == "ab\xC5\x9F");
  CHECK(pf::WholeCharacters("\xE6\xB1") == "");
  CHECK(pf::WholeCharacters("abc") == "abc");
  CHECK(pf::WholeCharacters("") == "");
}

void Remembering() {
  CHECK(!pf::RememberTickedAtStart(false, true));
  CHECK(!pf::RememberTickedAtStart(true, true));
  CHECK(pf::RememberTickedAtStart(true, false));
  CHECK(!pf::RememberTickedAtStart(false, false));
  CHECK(pf::KeepsChosenName(false, true));
  CHECK(!pf::KeepsChosenName(false, false));
  CHECK(pf::KeepsChosenName(true, false));
}

int main() {
  const fs::path base = fs::current_path() / "profile_store_test_files";
  std::error_code ec;
  fs::remove_all(base, ec);
  fs::create_directories(base);
  try {
    Run(base);
    Remembering();
  } catch (const std::exception& error) {
    std::printf("FAIL an exception escaped: %s\n", error.what());
    ++g_failures;
  }
  fs::remove_all(base, ec);
  if (g_failures) return 1;
  std::printf("profile store: all checks passed\n");
  return 0;
}

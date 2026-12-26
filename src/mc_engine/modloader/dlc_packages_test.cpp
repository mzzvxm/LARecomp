// A check of which content folders the game is handed (dlc_packages.h). No game, no SDK. Build:
//   cmake --build <build dir> --target larecomp_dlc_packages_test, then run it; exit 0 = passed.

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <system_error>
#include <vector>

#include "dlc_packages.h"

namespace fs = std::filesystem;
using namespace mc::modloader;

namespace {

int g_failed = 0;

#define CHECK(cond)                                                \
    do {                                                           \
        if (!(cond)) {                                             \
            ++g_failed;                                            \
            std::printf("FAILED line %d: %s\n", __LINE__, #cond); \
        }                                                          \
    } while (0)

void Put(const fs::path& file, const char* text = "x") {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

}  // namespace

int main() {
    std::error_code ec;
    const fs::path root = fs::temp_directory_path() / "larecomp_dlc_packages_test";
    fs::remove_all(root, ec);
    const fs::path content = root / "00000002";

    Put(content / "Music" / "xarchive_dlc_a.rpf");
    Put(content / "OtherCapitals" / "XArchive_DLC_A.rpf");
    fs::create_directories(content / "Empty");
    Put(content / "Wrapper" / "Music" / "xarchive_dlc_a.rpf");  // a folder around the package
    Put(content / "Japan" / "xarchive_dlc_j.rpf");
    Put(content / "ZeroBytes" / "xarchive_dlc_a.rpf", "");
    Put(content / "Cut.installing" / "xarchive_dlc_a.rpf");  // an install that was cut short, however far it got
    const std::string full(kContentNameBytes, 'A');
    const std::string long_name = full + ".installing";  // the game would be handed this as `full`
    Put(content / full / "xarchive_dlc_a.rpf");
    Put(content / long_name / "half.bin");
    Put(content / "a_file_is_not_a_package");

    std::map<std::string, bool> flags;
    const auto set_enabled = [&](const std::string& name, bool enabled) {
        flags[name] = enabled;
        return true;
    };
    auto skipped = HideUnplayablePackages(content, set_enabled);

    CHECK(flags.at("Music") && flags.at("OtherCapitals") && flags.at(full));
    for (const char* name : {"Empty", "Wrapper", "Japan", "ZeroBytes", "Cut.installing"}) CHECK(!flags.at(name));
    CHECK(flags.size() == 8);  // the long name never reaches the switch: cut short, it would be the good package's
    CHECK(skipped.size() == 6);
    CHECK(!fs::exists(content / long_name));
    CHECK(fs::exists(root / kSkippedFolder / long_name / "half.bin"));
    CHECK(fs::exists(content / full / "xarchive_dlc_a.rpf"));
    CHECK(fs::exists(content / "Empty"));  // hidden, not moved
    for (const auto& package : skipped) {
        CHECK(!package.failed);
        CHECK(package.moved == (package.name == long_name));
        CHECK((package.state == PackageState::HalfInstalled) == (package.name == long_name || package.name == "Cut.installing"));
    }

    // The player completes a package: it is switched back on.
    Put(content / "Empty" / "xarchive_dlc_a.rpf");
    HideUnplayablePackages(content, set_enabled);
    CHECK(flags.at("Empty"));

    // A switch that fails: the folder is moved, beside one of the same name that was moved before.
    Put(content / long_name / "again.bin");
    skipped = HideUnplayablePackages(content, [](const std::string&, bool) { return false; });
    CHECK(!fs::exists(content / "Wrapper"));
    CHECK(fs::exists(root / kSkippedFolder / "Wrapper" / "Music" / "xarchive_dlc_a.rpf"));
    CHECK(fs::exists(root / kSkippedFolder / (long_name + "-2") / "again.bin"));
    CHECK(fs::exists(content / "Music"));

    CHECK(HideUnplayablePackages(root / "nothing here", set_enabled).empty());

    fs::remove_all(root, ec);
    std::printf(g_failed ? "%d check(s) failed\n" : "passed\n", g_failed);
    return g_failed ? 1 : 0;
}

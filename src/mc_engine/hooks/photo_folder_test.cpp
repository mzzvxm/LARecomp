// Tests of where the exported photos go, on all three systems. No game and no SDK:
//   c++ -std=c++20 photo_folder_test.cpp -o photo_folder_test && ./photo_folder_test
#include "photo_folder.h"

#include <cstdio>
#include <set>
#include <string>

namespace pf = larecomp::photo_folder;

namespace {

int g_failures = 0;

void Expect(const std::string& got, const std::string& want, int line) {
    if (got == want) return;
    std::printf("line %d: got \"%s\", want \"%s\"\n", line, got.c_str(), want.c_str());
    ++g_failures;
}
#define EXPECT(got, want) Expect((got), (want), __LINE__)

// The folder chosen when every folder but the ones listed can be written.
std::string Choose(const pf::Places& places, const std::set<std::string>& refused = {}) {
    return pf::ExportFolder(places, [&](const std::string& folder) { return !refused.contains(folder); });
}

void Windows() {
    pf::Places p;
    p.os = pf::Os::kWindows;
    p.home = "C:\\Users\\ana";
    p.pictures = "C:\\Users\\ana\\Pictures";
    p.user_root = "C:\\Users\\ana\\Documents\\larecomp";
    EXPECT(Choose(p), "C:\\Users\\ana\\Pictures\\LARecomp");
    EXPECT(pf::DisplayFolder(Choose(p), p), "Pictures\\LARecomp");
    EXPECT(Choose(p, {"C:\\Users\\ana\\Pictures\\LARecomp"}), "C:\\Users\\ana\\Documents\\larecomp\\photos");
    EXPECT(pf::DisplayFolder("C:\\Users\\ana\\Documents\\larecomp\\photos", p), "Documents\\larecomp\\photos");

    // Pictures moved to OneDrive, or to another drive.
    p.pictures = "C:\\Users\\ana\\OneDrive\\Pictures";
    EXPECT(pf::DisplayFolder(Choose(p), p), "OneDrive\\Pictures\\LARecomp");
    p.pictures = "D:\\Pictures";
    EXPECT(pf::DisplayFolder(Choose(p), p), "D:\\Pictures\\LARecomp");

    // No Pictures folder at all.
    p.pictures.clear();
    EXPECT(Choose(p), "C:\\Users\\ana\\Documents\\larecomp\\photos");

    // A folder set by the player, with forward slashes.
    EXPECT(pf::DisplayFolder("E:/shots/", p), "E:\\shots");
}

void Mac() {
    pf::Places p;
    p.os = pf::Os::kMac;
    p.home = "/Users/ana";
    p.user_root = "/Users/ana/.local/share/larecomp";
    // What Linux's file says does not count on a Mac.
    p.user_dirs = "XDG_PICTURES_DIR=\"$HOME/Elsewhere\"\n";
    EXPECT(Choose(p), "/Users/ana/Pictures/LARecomp");
    EXPECT(pf::DisplayFolder(Choose(p), p), "Pictures/LARecomp");
    const std::string fallback = Choose(p, {"/Users/ana/Pictures/LARecomp"});
    EXPECT(fallback, "/Users/ana/.local/share/larecomp/photos");
    EXPECT(pf::DisplayFolder(fallback, p), "~/.local/share/larecomp/photos");

    p.home.clear();
    p.user_root.clear();
    EXPECT(Choose(p), "./photos");
}

void Linux() {
    pf::Places p;
    p.os = pf::Os::kLinux;
    p.home = "/home/deck";
    p.user_root = "/home/deck/.local/share/larecomp";
    EXPECT(Choose(p), "/home/deck/Pictures/LARecomp");

    p.user_dirs =
        "# This file is written by xdg-user-dirs-update\n"
        "XDG_MUSIC_DIR=\"$HOME/Musik\"\n"
        "XDG_PICTURES_DIR=\"$HOME/Bilder\"\n";
    EXPECT(Choose(p), "/home/deck/Bilder/LARecomp");
    EXPECT(pf::DisplayFolder(Choose(p), p), "Bilder/LARecomp");

    p.user_dirs = "XDG_PICTURES_DIR=\"/mnt/card/My \\\"best\\\" shots\"\r\n";
    EXPECT(Choose(p), "/mnt/card/My \"best\" shots/LARecomp");

    // Turned off, commented out, relative, or broken: ~/Pictures.
    for (const char* text : {"XDG_PICTURES_DIR=\"$HOME/\"\n", "XDG_PICTURES_DIR=\"$HOME\"\n",
                             "# XDG_PICTURES_DIR=\"/nope\"\n", "XDG_PICTURES_DIR=\"Bilder\"\n",
                             "XDG_PICTURES_DIR=\"$HOMEBilder\"\n", "XDG_PICTURES_DIR=\"/half", ""}) {
        p.user_dirs = text;
        EXPECT(Choose(p), "/home/deck/Pictures/LARecomp");
    }

    // A later line replaces an earlier one.
    p.user_dirs = "XDG_PICTURES_DIR=\"$HOME/a\"\nXDG_PICTURES_DIR=\"$HOME/b\"";
    EXPECT(Choose(p), "/home/deck/b/LARecomp");

    // A long folder outside home keeps its last two names.
    EXPECT(pf::DisplayFolder("/run/media/deck/0123456789abcdef0123456789abcdef/Pictures/LARecomp", p),
           ".../Pictures/LARecomp");
    // A folder that only starts like home is not inside it.
    EXPECT(pf::DisplayFolder("/home/deckard/Pictures/LARecomp", p), "/home/deckard/Pictures/LARecomp");
}

}  // namespace

int main() {
    Windows();
    Mac();
    Linux();
    if (g_failures) {
        std::printf("%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("photo folder: all passed\n");
    return 0;
}

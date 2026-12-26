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
    EXPECT(pf::DisplayFolder(Choose(p), p), "Pictures\\LARecomp");

    // Outside the home folder only the last two names show, so no user name does.
    p.pictures = "D:\\Users\\ana\\Pictures";
    EXPECT(pf::DisplayFolder(Choose(p), p), "Pictures\\LARecomp");
    p.pictures = "\\\\nas\\homes\\ana\\Pictures";
    EXPECT(pf::DisplayFolder(Choose(p), p), "Pictures\\LARecomp");
    // The name is one of the last two: only what follows it.
    EXPECT(pf::DisplayFolder("D:\\ana\\LARecomp", p), "LARecomp");
    EXPECT(pf::DisplayFolder("D:\\backup\\Banana", p), "backup\\Banana");  // three letters: whole names only
    EXPECT(pf::DisplayFolder("\\\\nas\\ANA", p), "...");
    EXPECT(pf::DisplayFolder("D:\\ana", p), "...");

    // The same folder in other letters' case is still the home folder.
    p.pictures = "c:\\users\\ANA\\Pictures";
    EXPECT(pf::DisplayFolder(Choose(p), p), "Pictures\\LARecomp");
    // USERPROFILE in its short form.
    p.home = "C:\\Users\\ANADEL~1";
    p.pictures = "C:\\Users\\Ana Delgado\\Pictures";
    EXPECT(pf::DisplayFolder(Choose(p), p), "Pictures\\LARecomp");
    // A longer name counts inside a folder name too.
    p.home = "C:\\Users\\Delgado";
    EXPECT(pf::DisplayFolder("D:\\delgado photos\\LARecomp", p), "LARecomp");
    EXPECT(pf::DisplayFolder("D:\\shots\\delgado photos", p), "...");
    p.home = "C:\\Users\\ana";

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

    // Outside home, the last two names.
    EXPECT(pf::DisplayFolder("/run/media/deck/0123456789abcdef0123456789abcdef/Pictures/LARecomp", p),
           "Pictures/LARecomp");
    // A folder that only starts like home is not inside it.
    EXPECT(pf::DisplayFolder("/home/deckard/Pictures/LARecomp", p), "Pictures/LARecomp");
    // Another path to the same home folder (Fedora's /var/home).
    p.home = "/home/ana";
    EXPECT(pf::DisplayFolder("/var/home/ana/Pictures/LARecomp", p), "Pictures/LARecomp");
    // Too long from home: the last two names.
    EXPECT(pf::DisplayFolder("/home/ana/a folder with a very long name indeed/another one/shots", p),
           "another one/shots");

    // Accented names are shown; letters the game's font lacks are not.
    EXPECT(pf::DisplayFolder("/home/ana/Im\xC3\xA1genes/LARecomp", p), "Im\xC3\xA1genes/LARecomp");
    EXPECT(pf::DisplayFolder("/home/ana/\xD0\xA4\xD0\xBE\xD1\x82\xD0\xBE/LARecomp", p), "Pictures/LARecomp");
    EXPECT(pf::DisplayFolder("/home/ana/\xE5\x86\x99\xE7\x9C\x9F/LARecomp", p), "Pictures/LARecomp");

    // A long text is cut between characters.
    EXPECT(pf::CutUtf8("ab\xC3\xA1", 3), "ab");
    EXPECT(pf::CutUtf8("ab\xC3\xA1", 4), "ab\xC3\xA1");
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

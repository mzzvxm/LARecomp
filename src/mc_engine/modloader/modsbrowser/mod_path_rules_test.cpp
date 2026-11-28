// Checks mod_path_rules.h without the game (exit 0 = passed):
//   cmake --build <build dir> --target larecomp_mod_path_rules_test, then run
//   <build dir>/larecomp_mod_path_rules_test.
#include <cstdio>
#include <string>

#include "mod_path_rules.h"

namespace {

int g_failed = 0;
int g_checked = 0;

void Check(bool ok, const char* what, const std::string& input) {
    ++g_checked;
    if (ok) return;
    ++g_failed;
    std::printf("FAIL %s: [%s]\n", what, input.c_str());
}

}  // namespace

int main() {
    using namespace larecomp::browser;

    for (const char* bad : {"a.exe.", "b.exe ", "d./file.png", "d /file.png", "CON", "con.txt",
                            "d/nul", "COM1.png", "LPT\xC2\xB9.x", "aux .txt", "x.EXE", "a:b",
                            "a\\b", "../x", "x/./y", "x//y", "x?.png", "x.png ", "/x", "x/",
                            "a.hta", "a.Url", "dir/a.ps1", "a\x01.png", ".hidden", ""})
        Check(!ValidModPath(bad), "path must be refused", bad);
    Check(!ValidModPath(std::string(401, 'a')), "path of 401 characters must be refused", "401");

    for (const char* good : {"ok/file.png", "COM10.png", "console.txt", "mod.toml",
                             "files/ui/mc4stringtable.strtbl", "a b/c d.xtd", "x.exe.txt"})
        Check(ValidModPath(good), "path must be accepted", good);
    Check(ValidModPath(std::string(400, 'a')), "path of 400 characters must be accepted", "400");

    for (const char* good : {"Mod-1.2", "a", "my_mod"})
        Check(ValidModName(good), "name must be accepted", good);
    for (const char* bad : {"mod.", "con", "Nul.pack", ".x", "a b", "a/b", "\xC3\xA9", ""})
        Check(!ValidModName(bad), "name must be refused", bad);
    Check(!ValidModName(std::string(65, 'a')), "name of 65 characters must be refused", "65");

    Check(FoldAscii("AbC") == "abc", "FoldAscii", "AbC");

    std::printf("%d checks, %d failed\n", g_checked, g_failed);
    return g_failed ? 1 : 0;
}

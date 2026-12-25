// Check of mod_rules.h and the other modloader pieces that need no game.
#include "mod_rules.h"

#include <cstdio>
#include <vector>

namespace {

namespace rules = mc::modloader::rules;

int g_failures = 0;
int g_checks = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAILED: %s\n", what);
    }
}

// A car part with some spare submeshes, and the triangles written into it.
struct Part {
    size_t spare = 0;
    std::vector<int> written;
};

void SplitPasses() {
    // The first piece goes into the pass's own submesh, the others need a spare one.
    const auto place = [](Part& part, size_t i) {
        if (i != 0) {
            if (part.spare == 0) return false;
            --part.spare;
        }
        part.written.push_back(static_cast<int>(i));
        return true;
    };
    Part enough{2, {}};
    Check(rules::AllOrNothing(enough, 3, place) && enough.written.size() == 3 && enough.spare == 0,
          "split: every piece has a host");
    Part short_of_one{1, {}};
    Check(!rules::AllOrNothing(short_of_one, 3, place) && short_of_one.written.empty() &&
              short_of_one.spare == 1,
          "split: one host too few leaves the part untouched");
}

void CatalogNames() {
    Check(rules::CatalogName("whl_am_Juice-2"), "names: letters, digits, _ and -");
    Check(rules::CatalogName("abcdefghijklmnopqrstuvwxyz01234"), "names: 31 characters");
    Check(!rules::CatalogName("abcdefghijklmnopqrstuvwxyz012345"), "names: 32 characters");
    Check(!rules::CatalogName("my wheel - copy"), "names: blanks");
    Check(!rules::CatalogName("wheel{2}"), "names: braces");
    Check(!rules::CatalogName("roda_\xc3\xa9"), "names: outside ASCII");
    Check(!rules::CatalogName(""), "names: empty");
}

}  // namespace

int main() {
    CatalogNames();
    SplitPasses();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}

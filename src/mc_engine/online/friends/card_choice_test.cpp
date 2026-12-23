// Whose card a number opens, and when a name is warned about (card_choice.h). No game, no SDK, no network.
#include "card_choice.h"

#include <cstdio>

namespace fr = larecomp::friends;

namespace {

int g_failed = 0;
void Check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++g_failed;
    }
}

fr::Person Named(const char* nick, uint64_t xuid, bool guest = false) {
    fr::Person p;
    p.nick = nick;
    p.xuid = xuid;
    p.guest = guest;
    return p;
}

}  // namespace

int main() {
    fr::View view;
    view.self = Named("Renamed", 1);
    view.friends = {Named("Alice", 2)};
    view.recent = {Named("Visitor", 3, true)};

    const fr::Person* p = nullptr;
    Check(fr::FindByNumber(view, 1, 70, p) == fr::Who::kSelf && p == &view.self, "your own number");
    Check(fr::FindByNumber(view, 2, 70, p) == fr::Who::kFriend && p == &view.friends[0], "a friend by number");
    Check(fr::FindByNumber(view, 3, 70, p) == fr::Who::kRecent && p == &view.recent[0], "a guest by number");

    Check(fr::FindByNumber(view, 70, 70, p) == fr::Who::kSelf && p == &view.self, "your own ride's number");
    Check(fr::FindByNumber(view, 0, 0, p) == fr::Who::kUnknown, "no ride key stands for no number");

    // A stranger's number, whatever name comes with it, is nobody on the lists.
    p = nullptr;
    Check(fr::FindByNumber(view, 99, 70, p) == fr::Who::kUnknown && !p, "a stranger's number");

    Check(fr::NameLooksKnown(view, "Alice"), "a stranger with a friend's name");
    Check(fr::NameLooksKnown(view, "A1ic3"), "look-alike letters");
    Check(fr::NameLooksKnown(view, "a l_i-c.e"), "separators");
    Check(fr::NameLooksKnown(view, "RENAMED"), "your own name");
    Check(!fr::NameLooksKnown(view, "Visitor"), "a guest's name is no one to mistake for");
    Check(!fr::NameLooksKnown(view, "Bob"), "another name");
    Check(!fr::NameLooksKnown(view, ""), "no name");
    Check(!fr::NameLooksKnown(view, " - "), "only separators");

    if (!g_failed) std::printf("card_choice_test: all checks passed\n");
    return g_failed ? 1 : 0;
}

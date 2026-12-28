// SPDX-License-Identifier: GPL-3.0-only
// Checks of chat_layout.h. No game, no SDK, no ImGui:
//   cmake --build <dir> --target larecomp_chat_layout_test   (exit 0 = passed)

#include "chat_layout.h"

#include <cstdio>
#include <limits>
#include <string>

using namespace larecomp::chat;

static int g_checks = 0, g_failed = 0;
#define CHECK(x)                                           \
    do {                                                   \
        ++g_checks;                                        \
        if (!(x)) {                                        \
            ++g_failed;                                    \
            std::printf("FAIL line %d: %s\n", __LINE__, #x); \
        }                                                  \
    } while (0)

static bool Near(double a, double b, double by = 0.6) { return std::abs(a - b) <= by; }
static bool Same(const Box& a, const Box& b) {
    return Near(a.x, b.x) && Near(a.y, b.y) && Near(a.w, b.w) && Near(a.h, b.h);
}
static bool Inside(const Box& b, float w, float h) {
    return b.x >= kScreenMargin - 0.1f && b.y >= kScreenMargin - 0.1f && b.x + b.w <= w - kScreenMargin + 0.1f &&
           b.y + b.h <= h - kScreenMargin + 0.1f;
}

int main() {
    constexpr float kFont = 24.0f;

    // The default box is where the first version of the chat had it.
    const Box start = Place({}, 1920, 1080, kFont);
    CHECK(Near(start.x, 16) && Near(start.w, 614.4) && Near(start.h, 367.2));
    CHECK(Near(start.y, 16 + (1080 - 32 - 367.2) * 0.62));

    // Whatever the settings hold, the box is on the screen.
    const double odd[] = {-1, 0, 0.001, 0.5, 1, 7, std::numeric_limits<double>::quiet_NaN(),
                          std::numeric_limits<double>::infinity()};
    const float screens[][2] = {{1920, 1080}, {1280, 720}, {3840, 2160}, {640, 480}, {1280, 800}, {5120, 1440}};
    for (const auto& s : screens) {
        for (const double a : odd) {
            for (const double b : odd) CHECK(Inside(Place({a, b, b, a}, s[0], s[1], kFont), s[0], s[1]));
        }
    }

    // A drag comes back where it was left.
    const Box moved{900, 300, start.w, start.h};
    const Layout after_move = Dragged({}, start, moved, 1920, 1080);
    CHECK(after_move.w < 0 && after_move.h < 0);
    CHECK(Same(Place(after_move, 1920, 1080, kFont), moved));
    const Box sized{700, 200, 800, 500};
    const Layout after_size = Dragged(after_move, moved, sized, 1920, 1080);
    CHECK(Same(Place(after_size, 1920, 1080, kFont), sized));

    // A box sized from its right edge stays where it was, with its place saved to four decimals.
    Layout saved = Dragged({}, start, {493, 315, 814, 367}, 1920, 1080);
    for (double* share : {&saved.x, &saved.y, &saved.w, &saved.h}) *share = std::round(*share * 10000) / 10000;
    const Box resized = Whole(Place(saved, 1920, 1080, kFont));
    CHECK(resized.x == 493 && resized.y == 315 && resized.w == 814);

    // Off the screen goes back in, and a corner is a corner on any resolution.
    const Layout corner = Dragged({}, start, {5000, 5000, start.w, start.h}, 1920, 1080);
    for (const auto& s : screens) {
        const Box b = Place(corner, s[0], s[1], kFont);
        CHECK(Near(b.x + b.w, s[0] - kScreenMargin) && Near(b.y + b.h, s[1] - kScreenMargin));
    }
    const Layout outside = Dragged({}, start, {-400, -400, start.w, start.h}, 1920, 1080);
    CHECK(outside.x == 0 && outside.y == 0);
    // As large as the screen: there is no room to have a share of.
    CHECK(Inside(Place(Dragged({}, start, {16, 16, 1888, 1048}, 1920, 1080), 1920, 1080, kFont), 1920, 1080));

    const Box low = PopupBox({16, 600, 600, 400}, 120, 1080);
    CHECK(low.y + low.h == 1000 && low.h == 120);
    const Box high = PopupBox({16, 16, 600, 400}, 120, 1080);
    CHECK(high.y == 16 && high.h == 120);
    CHECK(PopupBox({16, 16, 600, 400}, 900, 1080).h == 400);

    CHECK(Mentions("gg renan!", "Renan"));
    CHECK(Mentions("RENAN", "renan"));
    CHECK(Mentions("renan2 and renan", "renan"));
    CHECK(Mentions("yo Speed Demon, race?", "speed demon"));
    CHECK(!Mentions("renanzinho", "renan"));
    CHECK(!Mentions("xrenan", "renan"));
    CHECK(!Mentions("renan\xC3\xA3", "renan"));
    CHECK(!Mentions("hi", "renan"));
    CHECK(!Mentions("hi", ""));

    CHECK(NameColorIndex("Renan", 8) == NameColorIndex("renan", 8));
    CHECK(NameColorIndex("anything", 0) == 0);
    bool used[8] = {};
    for (int i = 0; i < 200; ++i) used[NameColorIndex("player" + std::to_string(i), 8)] = true;
    CHECK(std::all_of(std::begin(used), std::end(used), [](bool u) { return u; }));

    SentHistory sent;
    CHECK(!sent.Older("x") && !sent.Newer());
    sent.Add("one");
    sent.Add("two");
    sent.Add("two");
    CHECK(*sent.Older("typing") == "two");
    CHECK(*sent.Older("two") == "one");
    CHECK(!sent.Older("one"));
    CHECK(*sent.Newer() == "two");
    CHECK(*sent.Newer() == "typing");
    CHECK(!sent.Newer());
    CHECK(*sent.Older("discard me") == "two");
    sent.DiscardDraft();
    CHECK(!sent.Newer());
    CHECK(*sent.Older("new draft") == "two");
    CHECK(*sent.Newer() == "new draft");
    for (int i = 0; i < 50; ++i) sent.Add(std::to_string(i));
    int back = 0;
    while (sent.Older("")) ++back;
    CHECK(back == 20);

    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

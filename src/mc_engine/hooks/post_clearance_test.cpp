#include "post_clearance.h"

#include <cstdio>

int main() {
    using namespace mcla::hooks;
    int failures = 0;
    auto check = [&](bool ok, const char* what) {
        if (!ok) {
            std::fprintf(stderr, "Failed: %s\n", what);
            ++failures;
        }
    };
    const Axis up{0, 1, 0};
    const Axis low{-1, -0.5f, -2};
    const Axis high{1, 1, 2};
    const VerticalProjection post{up, -15.8149f};
    const float top = post.CapsuleTop({0, 7.0026f, 0}, up, 0.1737f, 7.4553f);
    check(std::abs(top + 1.357f) < 0.001f, "solid cap height");
    const VerticalProjection ramp{up, -1.2673f + 0.5f};
    check(ClearsPost(ramp.BoxBottom(low, high), top), "road above the post");
    check(!ClearsPost(top, top), "touching");

    const VerticalProjection grade{{0, 0.96f, -0.28f}, 1.5f};
    const float bottom = grade.BoxBottom(low, high);
    check(std::abs(bottom - 0.46f) < 0.001f, "downhill corner");
    check(!ClearsPost(bottom, 0.8f), "short post on the grade");
    check(!ClearsPost(bottom, 12), "street light on the grade");

    const VerticalProjection jump{{-0.6f, 0.8f, 0}, 14};
    check(ClearsPost(jump.BoxBottom(low, high), 12), "jump above a light");
    check(!ClearsPost(jump.BoxBottom(low, high), 13.1f), "rolled car still overlaps");
    return failures != 0;
}

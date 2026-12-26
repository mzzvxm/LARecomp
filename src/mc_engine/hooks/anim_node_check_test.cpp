// anim_node_check.h without the game: which swaps of an animation node are logged.

#include <cstdint>
#include <cstdio>
#include <map>
#include <optional>

#include "anim_node_check.h"

namespace {

using mcla::hooks::AnimSwap;

int g_failures = 0;

void Expect(const std::map<uint32_t, uint32_t>& guest, AnimSwap want, const char* what) {
    const auto read = [&guest](uint32_t address) -> std::optional<uint32_t> {
        const auto found = guest.find(address);
        if (found == guest.end()) return std::nullopt;
        return found->second;
    };
    const AnimSwap got = mcla::hooks::CheckAnimSwap(read, 0x40001000u);
    if (got == want) return;
    std::printf("FAILED: %s (got %d, wanted %d)\n", what, static_cast<int>(got), static_cast<int>(want));
    ++g_failures;
}

}  // namespace

int main() {
    constexpr uint32_t kNode = 0x40001000u, kTree = 0x40002000u, kOther = 0x40003000u;
    Expect({{kNode + 8, kTree}, {kNode + 12, 0}, {kTree + 8, kNode}}, AnimSwap::kSound, "the tree's top node");
    Expect({{kNode + 8, kTree}, {kNode + 12, 0}, {kTree + 8, 0}}, AnimSwap::kSound, "a tree whose top was taken out");
    Expect({{kNode + 12, kOther}}, AnimSwap::kSound, "a node under another");
    Expect({}, AnimSwap::kNodeUnreadable, "a node that cannot be read");
    // The crash: the node's +8 was 0x000E4F75.
    Expect({{kNode + 8, 0x000E4F75u}, {kNode + 12, 0}}, AnimSwap::kTreeUnreadable, "the tree word of the crash");
    Expect({{kNode + 8, 0x000E4F75u}, {kNode + 12, 0}, {0x000E4F75u + 8, 0}}, AnimSwap::kTreeUnreadable, "an odd tree address that reads");
    Expect({{kNode + 8, kTree}, {kNode + 12, 0}}, AnimSwap::kTreeUnreadable, "a tree that cannot be read");
    Expect({{kNode + 8, kTree}, {kNode + 12, 0}, {kTree + 8, kOther}}, AnimSwap::kTreeHoldsAnother, "a tree that holds another node");
    if (g_failures != 0) return 1;
    std::printf("anim_node_check: all checks passed\n");
    return 0;
}

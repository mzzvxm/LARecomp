#pragma once
// ===========================================================================
// The check behind the log line of the game's animation node swap (anim_node_check.cpp). Pure: no guest, no SDK; anim_node_check_test.cpp checks it.
// ===========================================================================
// sub_8246AA78(r3 = the old node, r4 = the new one) puts the new node where the old one was in an animation tree. A node keeps its tree at +8 and its
// parent node at +12, and a tree keeps its top node at +8. With no parent the game writes the new node to (old->+8)->+8 without looking. A player's
// game crashed on that write: the old node's +8 held 0x000E4F75, so what the tree still pointed at was no longer a node of it. What had written over
// it could not be read out of the log.
// ===========================================================================

#include <cstdint>
#include <optional>

namespace mcla::hooks {

inline constexpr uint32_t kAnimNodeTreeOffset = 8;    // a node: its tree
inline constexpr uint32_t kAnimNodeParentOffset = 12;  // a node: its parent node
inline constexpr uint32_t kAnimTreeTopOffset = 8;     // a tree: its top node

enum class AnimSwap {
  kSound,
  kNodeUnreadable,    // the old node itself cannot be read
  kTreeUnreadable,    // the old node is a top node and its +8 is no readable, aligned tree
  kTreeHoldsAnother,  // the old node is a top node and its tree's top is a different node
};

// `read(address)` returns the guest word, or nothing when the address cannot be read.
template <class Read>
AnimSwap CheckAnimSwap(Read&& read, uint32_t old_node) {
  const std::optional<uint32_t> parent = read(old_node + kAnimNodeParentOffset);
  if (!parent) return AnimSwap::kNodeUnreadable;
  if (*parent != 0) return AnimSwap::kSound;  // the game swaps under the parent and leaves the tree's top alone
  const std::optional<uint32_t> tree = read(old_node + kAnimNodeTreeOffset);
  if (!tree) return AnimSwap::kNodeUnreadable;
  if ((*tree & 3u) != 0) return AnimSwap::kTreeUnreadable;
  const std::optional<uint32_t> top = read(*tree + kAnimTreeTopOffset);
  if (!top) return AnimSwap::kTreeUnreadable;
  // A tree with no top is one the old node was already taken out of.
  return *top == 0 || *top == old_node ? AnimSwap::kSound : AnimSwap::kTreeHoldsAnother;
}

}  // namespace mcla::hooks

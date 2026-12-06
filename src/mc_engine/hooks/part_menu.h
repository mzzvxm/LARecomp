#pragma once

#include <cstdint>

namespace part_menu {

// Lines of the garage's part list (part_menu.cpp).
constexpr uint32_t kRows = 10;
// Variants below this are remembered as bought by the save.
constexpr uint32_t kRememberedVariants = 8;

}  // namespace part_menu

// part_menu.cpp, called from ShowroomRows_8269381C (showroom.cpp) right after the
// statechart loader parsed an <include>'s count into `count_addr`; true when the
// include was the part list's.
bool PartMenu_RaiseIncludeCount(uint8_t* base, uint32_t src_addr, uint32_t count_addr);

// part_menu.cpp, once per UI update after mcUIManager::Update (swf_dom.cpp).
// Guest thread only.
void PartMenu_ScrollTick(uint8_t* base);

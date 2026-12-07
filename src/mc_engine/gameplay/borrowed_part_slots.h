#pragma once

#include <cstdint>

namespace larecomp::borrowed_parts {

inline constexpr uint32_t kGameVariants = 10;
inline constexpr uint32_t kPerDonor = 9;
inline constexpr uint32_t kDonorsPerSlot = 3;

struct Lender {
    uint32_t slot;
    uint32_t donors[kDonorsPerSlot];
};

inline constexpr Lender kLenders[] = {
    {6, {17, 18, 19}},
    {3, {15, 14, 24}},
    {9, {29, 30, 31}},
};

struct PartRef {
    uint32_t slot;
    uint32_t variant;
};

inline constexpr PartRef Resolve(uint32_t slot, uint32_t variant) {
    if (variant < kGameVariants) return {slot, variant};
    const uint32_t extra = variant - kGameVariants;
    const uint32_t donor = extra / kPerDonor;
    if (donor >= kDonorsPerSlot) return {slot, variant};
    for (const Lender& lender : kLenders) {
        if (lender.slot == slot) return {lender.donors[donor], extra % kPerDonor + 1};
    }
    return {slot, variant};
}

}  // namespace larecomp::borrowed_parts

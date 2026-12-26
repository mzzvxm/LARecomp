// Host checks of the custom music archive split, with made-up bank sizes.
#include <cstdint>
#include <cstdio>
#include <vector>

#include "archive_split.h"

namespace {

int failures = 0;

#define CHECK(x)                                                     \
    do {                                                             \
        if (!(x)) {                                                  \
            std::printf("FAIL line %d: %s\n", __LINE__, #x);         \
            ++failures;                                              \
        }                                                            \
    } while (0)

constexpr uint64_t kMiB = 1ull << 20;

struct Result {
    std::vector<uint64_t> starts[mc::music::kArchiveCap];
    uint64_t ends[mc::music::kArchiveCap] = {};
    int left_out = 0;
};

// Lays the banks out as an archive does: the header first, each file on a 2048
// byte boundary.
Result Pack(const std::vector<uint64_t>& sizes) {
    mc::music::ArchiveSplit split;
    Result out;
    for (uint64_t size : sizes) {
        const int archive = split.Fit(size);
        if (archive < 0) {
            ++out.left_out;
            continue;
        }
        split.Take(archive, size);
        uint64_t& end = out.ends[archive];
        if (!end) end = mc::music::kArchiveHeaderReserve;
        end = (end + 2047) & ~2047ull;
        out.starts[archive].push_back(end);
        end += size;
    }
    return out;
}

}  // namespace

int main() {
    {
        // 160 songs of 17 MB, 2.66 GB: one archive is not enough.
        const Result r = Pack(std::vector<uint64_t>(160, 17 * kMiB + 123));
        CHECK(!r.starts[1].empty());
        CHECK(r.starts[2].empty());
        CHECK(r.starts[0].size() + r.starts[1].size() == 160);
        CHECK(r.left_out == 0);
        for (size_t a = 0; a < mc::music::kArchiveCap; ++a) {
            CHECK(r.ends[a] <= 0x80000000ull);
            for (uint64_t start : r.starts[a]) CHECK(start < 0x80000000ull);
        }
    }
    {
        // More than four archives hold: the rest are counted, none is placed
        // past the limit.
        const Result r = Pack(std::vector<uint64_t>(600, 17 * kMiB));
        size_t placed = 0;
        for (size_t a = 0; a < mc::music::kArchiveCap; ++a) {
            placed += r.starts[a].size();
            CHECK(r.ends[a] <= 0x80000000ull);
        }
        CHECK(r.left_out > 0);
        CHECK(placed + static_cast<size_t>(r.left_out) == 600);
        CHECK(placed >= 4 * 119);
    }
    {
        // A short song still goes into the room a long one found too small.
        mc::music::ArchiveSplit split;
        for (int i = 0; i < 4; ++i) {
            CHECK(split.Fit(2000 * kMiB) == i);
            split.Take(i, 2000 * kMiB);
        }
        CHECK(split.Fit(100 * kMiB) == -1);
        CHECK(split.Fit(10 * kMiB) == 3);
    }
    {
        // Exactly the limit fits, one byte more does not, and asking changes
        // nothing.
        const mc::music::ArchiveSplit split;
        CHECK(split.Fit(mc::music::kArchivePayloadLimit) == 0);
        CHECK(split.Fit(mc::music::kArchivePayloadLimit + 1) == -1);
        CHECK(split.Used(0) == 0);
    }
    std::printf("archive_split_test: %d failure(s)\n", failures);
    return failures ? 1 : 0;
}

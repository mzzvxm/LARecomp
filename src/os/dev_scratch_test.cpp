// src/os/dev_scratch.h on Linux (and macOS), with real mappings: exit 0 = passed, else the number of the check that failed.
#include "os/dev_scratch.h"

#include <cstdio>
#include <cstdlib>

namespace {

void Check(bool ok, int number, const char* what) {
    if (ok) return;
    std::printf("FAIL %d: %s\n", number, what);
    std::exit(number);
}

char* Map(void* at, size_t bytes, int protection, int flags, int fd) {
    void* p = mmap(at, bytes, protection, flags, fd, 0);
    if (p == MAP_FAILED) {
        std::perror("mmap");
        std::exit(100);
    }
    return static_cast<char*>(p);
}

}  // namespace

int main() {
    using larecomp::os::MakeScratchWritable;
    using larecomp::os::ScratchRangeWritable;
    const auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    std::printf("page size %zu\n", page);

    // A read-only range, as the game's code image is.
    char* one = Map(nullptr, 4 * page, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1);
    Check(!ScratchRangeWritable(one + page, page), 1, "a read-only range is not writable");
    Check(MakeScratchWritable(one + page + 100, 200), 2, "it is made writable");
    one[page + 100] = 'a';
    one[page + 299] = 'b';
    Check(ScratchRangeWritable(one + page, page), 3, "and then says so, for its whole page");
    Check(!ScratchRangeWritable(one, page) && !ScratchRangeWritable(one + 2 * page, page), 4, "the pages beside it were left alone");
    Check(!ScratchRangeWritable(one + 2 * page - 1, 2), 5, "a range that runs into a read-only page is not writable");

    // A range over two mappings: a file-backed shared one, as the guest's memory is, with an anonymous one right behind it.
    std::FILE* file = std::tmpfile();
    Check(file && ftruncate(fileno(file), static_cast<off_t>(2 * page)) == 0, 6, "a file to map");
    char* room = Map(nullptr, 4 * page, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1);
    Map(room, 2 * page, PROT_READ, MAP_SHARED | MAP_FIXED, fileno(file));
    Map(room + 2 * page, 2 * page, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1);
    Check(!ScratchRangeWritable(room + page, 2 * page), 7, "two read-only mappings");
    Check(MakeScratchWritable(room + 2 * page - 8, 16), 8, "a range across both is made writable");
    for (int i = 0; i < 16; ++i) room[2 * page - 8 + i] = 'x';
    Check(ScratchRangeWritable(room + page, 2 * page), 9, "and is writable across the boundary");

    // A hole.
    char* holed = Map(nullptr, 3 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1);
    Check(ScratchRangeWritable(holed, 3 * page), 10, "three writable pages");
    munmap(holed + page, page);
    Check(!ScratchRangeWritable(holed, 3 * page), 11, "a hole in the range is not writable");
    Check(!MakeScratchWritable(holed, 3 * page), 12, "and cannot be made so");

    Check(!ScratchRangeWritable(one + page, 0) && !MakeScratchWritable(one, 0), 13, "an empty range is refused");
    std::printf("passed\n");
    return 0;
}

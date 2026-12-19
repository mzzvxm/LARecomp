// A check that needs no game: which source names an address of a crash report, and the arithmetic of a named frame (crash_names.h).
// Build: cmake --build <build dir> --target larecomp_crash_names_test, then run it; exit 0 = passed.
//
// The names file is made in memory (crash_symtab_build.h) and read through a callback, as the crash handler reads it; on Windows the same
// file is also written to a temporary file and read through ReadFileAt, the positioned read the handler uses, at offsets above 0 and above 4 GiB.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "crash_names.h"
#include "crash_symtab_build.h"

#ifdef _WIN32
#include <winioctl.h>  // FSCTL_SET_SPARSE
#endif

using namespace larecomp::crash;
using namespace larecomp::crash::names;
using larecomp::crash::symtab::ImageId;
using larecomp::crash::symtab::Io;
using larecomp::crash::symtab::Table;

namespace {

int g_checks = 0;
int g_failed = 0;
int g_skipped = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) {                                                  \
            ++g_failed;                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                               \
    } while (0)

constexpr uint64_t kBase = 0x00007FF700000000ull;
constexpr uint64_t kImageSize = 0x3000;

struct MemoryFile {
    std::vector<uint8_t> bytes;
    bool fail = false;
};
bool ReadMemory(void* context, uint64_t offset, void* buffer, size_t size) {
    auto* file = static_cast<MemoryFile*>(context);
    if (file->fail || offset + size > file->bytes.size()) return false;
    std::memcpy(buffer, file->bytes.data() + offset, size);
    return true;
}

// Two functions in a code section [0x1000, 0x1300): Alpha at 0x1000, Beta at 0x1100. Data follows at 0x2000.
std::vector<uint8_t> MakeNames(const ImageId& id) {
    std::vector<symtab::Symbol> symbols{{0x1000, "Alpha", true}, {0x1100, "Beta", true}};
    std::vector<symtab::Section> sections{{0x1000, 0x300, true}};
    return symtab::BuildFile(symbols, sections, id);
}

Own OwnOf(const Table* table, MemoryFile* file, bool makes_names_file = true, uint64_t image_size = kImageSize) {
    Own own;
    own.table = table;
    own.io = Io{&ReadMemory, file};
    own.image = OwnImage{kBase, image_size};
    own.build_makes_names_file = makes_names_file;
    return own;
}

struct Named {
    Answer answer;
    std::string name;
    uint64_t displacement;
};
Named Ask(const Own& own, uint64_t address, bool is_return = false) {
    char text[symtab::kMaxNameBytes + 1] = "unset";
    uint64_t displacement = 0xDEAD;
    Named result;
    result.answer = NameAddress(own, address, is_return, text, sizeof(text), &displacement);
    result.name = text;
    result.displacement = displacement;
    return result;
}

void TestWhichSourceNamesAnAddress() {
    // inside larecomp.exe, names open: the names file
    CHECK(ChooseSource(true, true, true) == Source::kNames);
    CHECK(ChooseSource(true, true, false) == Source::kNames);
    // inside larecomp.exe, no names open: a build that needs the file has no name to give (dbghelp would give the export's); a build that makes no file has a PDB
    CHECK(ChooseSource(true, false, true) == Source::kNoSymbol);
    CHECK(ChooseSource(true, false, false) == Source::kDbghelp);
    // another module: dbghelp, whatever the names are
    CHECK(ChooseSource(false, true, true) == Source::kDbghelp);
    CHECK(ChooseSource(false, false, true) == Source::kDbghelp);
    CHECK(ChooseSource(false, true, false) == Source::kDbghelp);
    CHECK(ChooseSource(false, false, false) == Source::kDbghelp);
    // the build says what it makes: MinGW writes the file
#if defined(__MINGW32__)
    CHECK(kBuildMakesNamesFile);
#else
    CHECK(!kBuildMakesNamesFile);
#endif
}

// A frame keeps the name the names file gives it while dbghelp is busy; only an address that needs dbghelp loses its name then.
void TestAFrameWhileDbghelpIsBusy() {
    for (const bool available : {true, false}) {
        CHECK(ChooseFrameName(Answer::kNamed, available) == FrameName::kOwnName);
        CHECK(ChooseFrameName(Answer::kNoName, available) == FrameName::kNoSymbol);
    }
    CHECK(ChooseFrameName(Answer::kNotMine, true) == FrameName::kFromDbghelp);
    CHECK(ChooseFrameName(Answer::kNotMine, false) == FrameName::kBusy);
    // with the names open the same frames give the same answers through the whole decision: an address in the image is named, another module's is not
    MemoryFile file{MakeNames(ImageId{})};
    Table table;
    CHECK(table.Open(Io{&ReadMemory, &file}, file.bytes.size(), ImageId{}, static_cast<uint32_t>(kImageSize)) == Table::State::kOpen);
    const Own own = OwnOf(&table, &file);
    CHECK(ChooseFrameName(Ask(own, kBase + 0x1100, false).answer, false) == FrameName::kOwnName);
    CHECK(ChooseFrameName(Ask(own, kBase + kImageSize + 0x100, false).answer, false) == FrameName::kBusy);
}

void TestAnAddressInTheImage() {
    MemoryFile file{MakeNames(ImageId{})};
    Table table;
    CHECK(table.Open(Io{&ReadMemory, &file}, file.bytes.size(), ImageId{}, static_cast<uint32_t>(kImageSize)) == Table::State::kOpen);
    const Own own = OwnOf(&table, &file);

    Named a = Ask(own, kBase + 0x1010);
    CHECK(a.answer == Answer::kNamed && a.name == "Alpha" && a.displacement == 0x10);
    Named start = Ask(own, kBase + 0x1100);
    CHECK(start.answer == Answer::kNamed && start.name == "Beta" && start.displacement == 0);

    // a return address belongs to the function that made the call: the byte before it. The offset printed is the address's own.
    Named ret = Ask(own, kBase + 0x1100, true);
    CHECK(ret.answer == Answer::kNamed && ret.name == "Alpha" && ret.displacement == 0x100);
    Named ret_inside = Ask(own, kBase + 0x1124, true);
    CHECK(ret_inside.answer == Answer::kNamed && ret_inside.name == "Beta" && ret_inside.displacement == 0x24);
    // the first byte of the first function, as a return address, falls before every name
    Named ret_first = Ask(own, kBase + 0x1000, true);
    CHECK(ret_first.answer == Answer::kNoName);
    CHECK(LookupAddress(0x1000, true) == 0xFFF && LookupAddress(0x1000, false) == 0x1000 && LookupAddress(0, true) == 0);

    // inside the image but where no function is: past the code section's end, and before the first function
    CHECK(Ask(own, kBase + 0x1300).answer == Answer::kNoName);
    CHECK(Ask(own, kBase + 0x2800).answer == Answer::kNoName);
    CHECK(Ask(own, kBase + 0x10).answer == Answer::kNoName);
    CHECK(Ask(own, kBase + kImageSize - 1).answer == Answer::kNoName);

    // outside the image: not ours, dbghelp is asked
    CHECK(Ask(own, kBase - 1).answer == Answer::kNotMine);
    CHECK(Ask(own, kBase + kImageSize).answer == Answer::kNotMine);
    CHECK(Ask(own, 0x00007FFC73B39C6Cull).answer == Answer::kNotMine);
    CHECK(Ask(own, 0).answer == Answer::kNotMine);
    // a return address just past the image's end belongs to the byte before it, which is in the image
    CHECK(Ask(own, kBase + kImageSize, true).answer == Answer::kNoName);
    // the image's size is not known (its headers could not be read): nothing is inside
    const Own unknown = OwnOf(&table, &file, true, 0);
    CHECK(Ask(unknown, kBase + 0x1010).answer == Answer::kNotMine);
    // a read that fails is "no name", not a guess
    file.fail = true;
    CHECK(Ask(own, kBase + 0x1010).answer == Answer::kNoName);
    file.fail = false;
}

void TestNoNamesOpen() {
    MemoryFile file{MakeNames(ImageId{})};
    Table never_opened;
    const Own mingw = OwnOf(&never_opened, &file, true);
    CHECK(Ask(mingw, kBase + 0x1010).answer == Answer::kNoName);          // "<no symbol>"
    CHECK(Ask(mingw, kBase + 0x1010, true).answer == Answer::kNoName);
    CHECK(Ask(mingw, 0x00007FFC73B39C6Cull).answer == Answer::kNotMine);  // another module: dbghelp
    const Own pdb = OwnOf(&never_opened, &file, false);
    CHECK(Ask(pdb, kBase + 0x1010).answer == Answer::kNotMine);           // the native build: dbghelp names it from the PDB
    const Own no_table = [&] {
        Own own = OwnOf(nullptr, &file, true);
        return own;
    }();
    CHECK(Ask(no_table, kBase + 0x1010).answer == Answer::kNoName);

    // a file of another build, a damaged file and a short one leave the table closed: the same answers
    ImageId other;
    other.bytes[0] = 1;
    Table refused;
    CHECK(refused.Open(Io{&ReadMemory, &file}, file.bytes.size(), other, static_cast<uint32_t>(kImageSize)) == Table::State::kOtherBuild);
    CHECK(Ask(OwnOf(&refused, &file), kBase + 0x1010).answer == Answer::kNoName);
    MemoryFile damaged{MakeNames(ImageId{})};
    damaged.bytes[0] = 'X';
    Table bad;
    CHECK(bad.Open(Io{&ReadMemory, &damaged}, damaged.bytes.size(), ImageId{}, static_cast<uint32_t>(kImageSize)) == Table::State::kNotATable);
    CHECK(Ask(OwnOf(&bad, &damaged), kBase + 0x1010).answer == Answer::kNoName);
    Table closed;
    MemoryFile empty;
    CHECK(closed.Open(Io{&ReadMemory, &empty}, 0, ImageId{}, static_cast<uint32_t>(kImageSize)) == Table::State::kNotATable);
    CHECK(Ask(OwnOf(&closed, &empty), kBase + 0x1010).answer == Answer::kNoName);
}

void TestTheStateLines() {
    char line[200];
    const char* id = "A6F16943A80928BB4C4C44205044422E";
    DescribeState(line, sizeof(line), State::kOpen, id, 61830, true);
    CHECK(std::strcmp(line, "larecomp.exe.sym, 61830 names (build id A6F16943A80928BB4C4C44205044422E)") == 0);
    DescribeState(line, sizeof(line), State::kNoFile, id, 0, true);
    CHECK(std::strcmp(line, "no names: larecomp.exe.sym is not beside the executable (build id A6F16943A80928BB4C4C44205044422E)") == 0);
    DescribeState(line, sizeof(line), State::kOtherBuild, id, 0, true);
    CHECK(std::strstr(line, "from another build") != nullptr && std::strstr(line, id) != nullptr);
    DescribeState(line, sizeof(line), State::kDamaged, id, 0, true);
    CHECK(std::strstr(line, "damaged") != nullptr);
    DescribeState(line, sizeof(line), State::kPathUnreadable, id, 0, true);
    CHECK(std::strstr(line, "path is not readable") != nullptr);
    DescribeState(line, sizeof(line), State::kHeadersUnreadable, nullptr, 0, true);
    CHECK(std::strcmp(line, "no names: the executable's headers cannot be read") == 0);
    // the native build has a PDB and no names file: its line says where the names come from, and never claims a file is missing
    DescribeState(line, sizeof(line), State::kFromPdb, id, 0, false);
    CHECK(std::strstr(line, "PDB") != nullptr && std::strstr(line, id) != nullptr);
    CHECK(std::strstr(line, "not beside") == nullptr && std::strstr(line, "no names") == nullptr);
    DescribeState(line, sizeof(line), State::kHeadersUnreadable, nullptr, 0, false);
    CHECK(std::strstr(line, "PDB") != nullptr && std::strstr(line, "no names") == nullptr);
    // a line that does not fit is cut, never run over
    char tight[16];
    DescribeState(tight, sizeof(tight), State::kNoFile, id, 0, true);
    CHECK(std::strlen(tight) == sizeof(tight) - 1);
}

#ifdef _WIN32
struct HandleFile {
    HANDLE handle = INVALID_HANDLE_VALUE;
};
bool ReadHandle(void* context, uint64_t offset, void* buffer, size_t size) {
    return ReadFileAt(static_cast<HandleFile*>(context)->handle, offset, buffer, size);
}

std::wstring TempFilePath(const wchar_t* name) {
    wchar_t folder[MAX_PATH] = {};
    const DWORD length = GetTempPathW(MAX_PATH, folder);
    std::wstring path(folder, length);
    return path + name + std::to_wstring(GetCurrentProcessId());
}

void TestThePositionedRead() {
    const std::wstring path = TempFilePath(L"larecomp_crash_names_test_");
    HANDLE writer = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    CHECK(writer != INVALID_HANDLE_VALUE);
    if (writer == INVALID_HANDLE_VALUE) return;
    // the real names file: written, then read back through the handle the handler keeps (opened again, share-delete, as the handler does)
    const std::vector<uint8_t> names = MakeNames(ImageId{});
    DWORD wrote = 0;
    CHECK(WriteFile(writer, names.data(), static_cast<DWORD>(names.size()), &wrote, nullptr) && wrote == names.size());
    HandleFile file;
    file.handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(file.handle != INVALID_HANDLE_VALUE);
    if (file.handle == INVALID_HANDLE_VALUE) {
        CloseHandle(writer);
        return;
    }
    LARGE_INTEGER bytes{};
    CHECK(GetFileSizeEx(file.handle, &bytes) && static_cast<uint64_t>(bytes.QuadPart) == names.size());

    // reads at several offsets, in no order, each by its own offset (the file position is not shared)
    std::vector<uint8_t> copy(names.size());
    CHECK(ReadFileAt(file.handle, 0, copy.data(), 64) && std::memcmp(copy.data(), names.data(), 64) == 0);
    CHECK(ReadFileAt(file.handle, 64, copy.data() + 64, names.size() - 64) && std::memcmp(copy.data() + 64, names.data() + 64, names.size() - 64) == 0);
    uint8_t one = 0;
    CHECK(ReadFileAt(file.handle, names.size() - 1, &one, 1) && one == names.back());
    CHECK(ReadFileAt(file.handle, 1, &one, 1) && one == names[1]);
    // a read past the end is short: false. So is one of nothing the handle can give, and a size over what one call takes.
    CHECK(!ReadFileAt(file.handle, names.size() - 2, copy.data(), 8));
    CHECK(!ReadFileAt(file.handle, names.size() + 100, copy.data(), 1));
    CHECK(!ReadFileAt(INVALID_HANDLE_VALUE, 0, copy.data(), 1));
    std::vector<uint8_t> large(0x10000);
    CHECK(!ReadFileAt(file.handle, 0, large.data(), large.size()));

    // the table and a lookup through that read: every offset the lookup uses is above 0
    Table table;
    const Io io{&ReadHandle, &file};
    CHECK(table.Open(io, names.size(), ImageId{}, static_cast<uint32_t>(kImageSize)) == Table::State::kOpen);
    Own own;
    own.table = &table;
    own.io = io;
    own.image = OwnImage{kBase, kImageSize};
    own.build_makes_names_file = true;
    Named a = Ask(own, kBase + 0x1010);
    CHECK(a.answer == Answer::kNamed && a.name == "Alpha" && a.displacement == 0x10);
    Named b = Ask(own, kBase + 0x1100, true);
    CHECK(b.answer == Answer::kNamed && b.name == "Alpha" && b.displacement == 0x100);
    Named c = Ask(own, kBase + 0x11FF);
    CHECK(c.answer == Answer::kNamed && c.name == "Beta" && c.displacement == 0xFF);
    CloseHandle(file.handle);
    CloseHandle(writer);

    // an offset above 4 GiB: a sparse file with a few bytes there, read through OffsetHigh
    const std::wstring big_path = TempFilePath(L"larecomp_crash_names_big_");
    HANDLE big = CreateFileW(big_path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (big == INVALID_HANDLE_VALUE) {
        ++g_skipped;
        std::printf("skipped: no file above 4 GiB (the temporary file could not be made)\n");
        return;
    }
    DWORD returned = 0;
    const bool sparse = DeviceIoControl(big, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &returned, nullptr) != FALSE;
    LARGE_INTEGER at{};
    at.QuadPart = 0x100000010ll;
    const uint8_t marker[8] = {'N', 'A', 'M', 'E', 'S', 'A', 'T', 'H'};
    const bool placed = sparse && SetFilePointerEx(big, at, nullptr, FILE_BEGIN) && WriteFile(big, marker, sizeof(marker), &wrote, nullptr) && wrote == sizeof(marker);
    if (!placed) {
        ++g_skipped;
        std::printf("skipped: no sparse file above 4 GiB on this volume\n");
    } else {
        uint8_t back[8] = {};
        CHECK(ReadFileAt(big, 0x100000010ull, back, sizeof(back)) && std::memcmp(back, marker, sizeof(marker)) == 0);
        uint8_t wrong[8] = {};
        CHECK(ReadFileAt(big, 0x000000010ull, wrong, sizeof(wrong)) && std::memcmp(wrong, marker, sizeof(marker)) != 0);  // the high half of the offset counts
        CHECK(!ReadFileAt(big, 0x200000000ull, back, sizeof(back)));
    }
    CloseHandle(big);
}
#endif

}  // namespace

int main() {
    TestWhichSourceNamesAnAddress();
    TestAFrameWhileDbghelpIsBusy();
    TestAnAddressInTheImage();
    TestNoNamesOpen();
    TestTheStateLines();
#ifdef _WIN32
    TestThePositionedRead();
#else
    // ReadFileAt exists only on Windows; its checks belong to the Windows run and nothing is skipped here.
    std::printf("the positioned read of the names file (ReadFileAt) is Windows only: its checks run in the Windows build\n");
#endif
    std::printf("%d checks, %d failed, %d skipped\n", g_checks, g_failed, g_skipped);
    return g_failed == 0 ? 0 : 1;
}

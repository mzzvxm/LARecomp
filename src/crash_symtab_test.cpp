// A check that needs no game: the name file of a crash report (crash_symtab.h, crash_symtab_build.h).
// Build: cmake --build <build dir> --target larecomp_crash_symtab_test, then run it; exit 0 = passed.
//
// It makes a small PE32+ image by hand (two sections, a CodeView record, a COFF symbol table with short names, long names,
// a section symbol, a data symbol and one with an auxiliary record), turns it into a name file, and looks addresses up in
// the file the way the crash handler does (through a read callback, no allocation). Then it spoils the file in every way
// the handler must survive and checks that each one means "no name", never a wrong name.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "crash_symtab_build.h"
#include "crash_symtab_names.h"

using namespace larecomp::crash::symtab;

namespace {

int g_checks = 0;
int g_failed = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) {                                                  \
            ++g_failed;                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                               \
    } while (0)

void Put16(std::vector<uint8_t>& b, size_t at, uint16_t v) {
    b[at] = static_cast<uint8_t>(v);
    b[at + 1] = static_cast<uint8_t>(v >> 8);
}
void Put32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

struct FakeSymbol {
    std::string name;
    uint32_t value;
    int16_t section;
    uint8_t storage;
    uint8_t aux;
};

// A PE32+ image: .text at RVA 0x1000 (0x300 bytes, executable), .rdata at 0x2000 (the debug directory and the CodeView record).
std::vector<uint8_t> MakePe(const std::vector<FakeSymbol>& symbols, bool codeview, uint32_t stamp = 0x12345678) {
    std::vector<uint8_t> b(0x600, 0);
    b[0] = 'M';
    b[1] = 'Z';
    Put32(b, 0x3C, 0x80);
    const size_t nt = 0x80;
    b[nt] = 'P';
    b[nt + 1] = 'E';
    Put16(b, nt + 4, 0x8664);
    Put16(b, nt + 6, 2);  // sections
    Put32(b, nt + 8, stamp);
    Put16(b, nt + 20, 240);  // optional header bytes
    const size_t opt = nt + 24;
    Put16(b, opt, 0x20B);
    Put32(b, opt + 56, 0x3000);  // SizeOfImage
    Put32(b, opt + 60, 0x200);   // SizeOfHeaders
    Put32(b, opt + 64, 0xABCD);  // CheckSum
    Put32(b, opt + 108, 16);
    if (codeview) {
        Put32(b, opt + 112 + 6 * 8, 0x2000);
        Put32(b, opt + 112 + 6 * 8 + 4, 28);
    }
    const size_t sections = opt + 240;
    auto section = [&](int i, const char* name, uint32_t vsize, uint32_t va, uint32_t raw, uint32_t at, uint32_t flags) {
        const size_t s = sections + static_cast<size_t>(i) * 40;
        std::memcpy(&b[s], name, std::strlen(name));
        Put32(b, s + 8, vsize);
        Put32(b, s + 12, va);
        Put32(b, s + 16, raw);
        Put32(b, s + 20, at);
        Put32(b, s + 36, flags);
    };
    section(0, ".text", 0x300, 0x1000, 0x200, 0x200, 0x60000020);
    section(1, ".rdata", 0x100, 0x2000, 0x200, 0x400, 0x40000040);
    if (codeview) {
        const size_t dir = 0x400;  // RVA 0x2000
        Put32(b, dir + 12, 2);     // CodeView
        Put32(b, dir + 16, 40);
        Put32(b, dir + 20, 0x2020);
        Put32(b, dir + 24, 0x420);
        b[0x420] = 'R';
        b[0x421] = 'S';
        b[0x422] = 'D';
        b[0x423] = 'S';
        for (int i = 0; i < 16; ++i) b[0x424 + i] = static_cast<uint8_t>(0xA0 + i);
    }
    // the symbol table and string table go after the sections
    std::vector<uint8_t> strings(4, 0);
    std::vector<uint8_t> table;
    uint32_t entries = 0;
    for (const FakeSymbol& s : symbols) {
        uint8_t entry[18] = {};
        if (s.name.size() <= 8) {
            std::memcpy(entry, s.name.data(), s.name.size());
        } else {
            const uint32_t at = static_cast<uint32_t>(strings.size());
            strings.insert(strings.end(), s.name.begin(), s.name.end());
            strings.push_back(0);
            for (int i = 0; i < 4; ++i) entry[4 + i] = static_cast<uint8_t>(at >> (8 * i));
        }
        for (int i = 0; i < 4; ++i) entry[8 + i] = static_cast<uint8_t>(s.value >> (8 * i));
        entry[12] = static_cast<uint8_t>(static_cast<uint16_t>(s.section));
        entry[13] = static_cast<uint8_t>(static_cast<uint16_t>(s.section) >> 8);
        entry[16] = s.storage;
        entry[17] = s.aux;
        table.insert(table.end(), entry, entry + 18);
        ++entries;
        for (int a = 0; a < s.aux; ++a) {
            table.insert(table.end(), 18, 0xEE);  // an auxiliary record, which must be skipped, not read as a symbol
            ++entries;
        }
    }
    for (int i = 0; i < 4; ++i) strings[i] = static_cast<uint8_t>(strings.size() >> (8 * i));
    Put32(b, nt + 12, static_cast<uint32_t>(b.size()));
    Put32(b, nt + 16, entries);
    b.insert(b.end(), table.begin(), table.end());
    b.insert(b.end(), strings.begin(), strings.end());
    return b;
}

std::vector<FakeSymbol> StandardSymbols() {
    return {
        {".text", 0, 1, 3, 1},                       // a section symbol with an auxiliary record: not a name
        {"WinMainCRTStartup", 0x000, 1, 2, 0},       // external, long name
        {"sub_82123456", 0x100, 1, 3, 0},            // local, like every function ThinLTO made local
        {"_ZN8larecomp5crash8FrameTwoEPVi", 0x180, 1, 3, 0},
        {"alias_a", 0x200, 1, 3, 0},                 // two names at one address: the global one is kept
        {"alias_global", 0x200, 1, 2, 0},
        {".l_start", 0x240, 1, 3, 0},                // an assembler label inside a function
        {"g_table", 0x10, 2, 3, 0},                  // data: not a code symbol
        {"absolute", 0x500, -1, 3, 0},               // absolute
        {"undefined", 0, 0, 2, 0},                   // undefined
    };
}

// The file is read through memory, as the test of the lookup's read callback.
struct MemoryFile {
    std::vector<uint8_t> bytes;
    int reads = 0;
    int fail_after = -1;  // reads that work before one fails; -1: never
};
bool ReadMemory(void* context, uint64_t offset, void* buffer, size_t size) {
    auto* file = static_cast<MemoryFile*>(context);
    ++file->reads;
    if (file->fail_after >= 0 && file->reads > file->fail_after) return false;
    if (offset + size > file->bytes.size()) return false;
    std::memcpy(buffer, file->bytes.data() + offset, size);
    return true;
}
Io IoOf(MemoryFile& file) { return Io{&ReadMemory, &file}; }

// An Io with no read callback that the optimiser cannot see is empty. Called as Io{}, a read that is never there is a call of a null function, which is undefined, so at the
// gate's optimisation level the compiler drops that call and a test passes without the guard it is meant to bind. Read through a volatile pointer, the callback is only known at run time.
Io EmptyIo() {
    static Io empty;
    Io* volatile hidden = &empty;
    return *hidden;
}

// The loaded image as a view: the file placed at its RVAs (the test image's sections are the only ones).
struct LoadedImage {
    std::vector<uint8_t> memory;
};
const uint8_t* AtLoaded(void* context, uint32_t rva, uint32_t size) {
    auto* image = static_cast<LoadedImage*>(context);
    if (static_cast<uint64_t>(rva) + size > image->memory.size()) return nullptr;
    return image->memory.data() + rva;
}
LoadedImage Load(const std::vector<uint8_t>& pe) {
    LoadedImage image;
    image.memory.assign(0x3000, 0);
    std::memcpy(image.memory.data(), pe.data(), 0x200);               // headers
    std::memcpy(image.memory.data() + 0x1000, pe.data() + 0x200, 0x200);  // .text
    std::memcpy(image.memory.data() + 0x2000, pe.data() + 0x400, 0x200);  // .rdata
    return image;
}

struct Made {
    std::vector<uint8_t> file;
    Extracted extracted;
};
Made MakeFile(const std::vector<uint8_t>& pe) {
    Made made;
    std::string error;
    const bool ok = ExtractFromPe(pe.data(), pe.size(), &made.extracted, &error);
    CHECK(ok);
    if (!ok) std::printf("  error: %s\n", error.c_str());
    for (Symbol& s : made.extracted.symbols) s.name = FileName(s.name);  // as the tool shapes them
    made.file = BuildFile(made.extracted.symbols, made.extracted.sections, made.extracted.id);
    return made;
}

std::string Name(const Table& table, MemoryFile& file, uint32_t rva, uint32_t* start = nullptr) {
    char text[kMaxNameBytes + 1] = {};
    uint32_t symbol_rva = 0;
    if (!table.Lookup(IoOf(file), rva, text, sizeof(text), &symbol_rva)) return "<none>";
    if (start) *start = symbol_rva;
    return text;
}

void TestExtract() {
    const auto pe = MakePe(StandardSymbols(), true);
    Extracted e;
    std::string error;
    CHECK(ExtractFromPe(pe.data(), pe.size(), &e, &error));
    CHECK(e.image_size == 0x3000);
    CHECK(e.id.bytes[0] == 0xA0 && e.id.bytes[15] == 0xAF);  // the CodeView GUID
    // the section symbol, the label, the data symbol, the absolute and the undefined one are not names
    CHECK(e.symbols.size() == 5);
    CHECK(e.symbols_in_table == 11);  // ten symbols and the section symbol's auxiliary record
    uint32_t seen = 0;
    for (const Symbol& s : e.symbols) {
        if (s.name == "sub_82123456") {
            CHECK(s.rva == 0x1100);
            CHECK(!s.external);
            ++seen;
        }
        if (s.name == "WinMainCRTStartup") {
            CHECK(s.rva == 0x1000 && s.external);
            ++seen;
        }
    }
    CHECK(seen == 2);
    CHECK(e.sections.size() == 2 && e.sections[0].code && !e.sections[1].code);

    // a damaged image is refused with a reason
    Extracted other;
    auto broken = pe;
    broken[0] = 'X';
    CHECK(!ExtractFromPe(broken.data(), broken.size(), &other, &error) && !error.empty());
    broken = pe;
    broken.resize(0x300);
    other = Extracted{};
    CHECK(!ExtractFromPe(broken.data(), broken.size(), &other, &error));  // the symbol table is past the end
    broken = pe;
    Put32(broken, 0x80 + 12, 0xFFFFFFF0u);  // symbol table at the end of the 32-bit range
    other = Extracted{};
    CHECK(!ExtractFromPe(broken.data(), broken.size(), &other, &error));
    // no symbol table: fine, and nothing to name
    auto stripped = MakePe({}, true);
    Put32(stripped, 0x80 + 12, 0);
    Put32(stripped, 0x80 + 16, 0);
    other = Extracted{};
    CHECK(ExtractFromPe(stripped.data(), stripped.size(), &other, &error) && other.symbols.empty());
}

void TestIds() {
    // the id read from the file and from the loaded image is the same, with a CodeView record and without one
    for (const bool codeview : {true, false}) {
        const auto pe = MakePe(StandardSymbols(), codeview);
        Extracted e;
        std::string error;
        CHECK(ExtractFromPe(pe.data(), pe.size(), &e, &error));
        LoadedImage loaded = Load(pe);
        ImageId id;
        uint32_t size = 0;
        CHECK(ImageIdOf(ImageView{&AtLoaded, &loaded}, &id, &size));
        CHECK(id == e.id && size == 0x3000);
        if (!codeview) CHECK(id.bytes[15] == 0xFD);
    }
    // a build with another time stamp is another build when it has no CodeView record
    ImageId a, b;
    uint32_t size = 0;
    LoadedImage one = Load(MakePe({}, false, 1));
    LoadedImage two = Load(MakePe({}, false, 2));
    CHECK(ImageIdOf(ImageView{&AtLoaded, &one}, &a, &size) && ImageIdOf(ImageView{&AtLoaded, &two}, &b, &size));
    CHECK(a != b);
    // the strip changes SizeOfImage (and the check sum): without a CodeView record the id must not depend on either
    auto stripped_pe = MakePe({}, false, 1);
    Put32(stripped_pe, 0x80 + 24 + 56, 0x2400);  // SizeOfImage
    Put32(stripped_pe, 0x80 + 24 + 64, 0);       // CheckSum
    LoadedImage three = Load(stripped_pe);
    ImageId c;
    CHECK(ImageIdOf(ImageView{&AtLoaded, &three}, &c, &size) && size == 0x2400 && c == a);
    // not an image
    LoadedImage junk;
    junk.memory.assign(0x1000, 0x41);
    CHECK(!ImageIdOf(ImageView{&AtLoaded, &junk}, &a, &size));
    CHECK(!ImageIdOf(ImageView{}, &a, &size));
    char text[33];
    IdText(ImageId{{0x01, 0xAB, 0xFF}}, text);
    CHECK(std::strcmp(text, "01ABFF00000000000000000000000000") == 0);
}

void TestLookup() {
    Made made = MakeFile(MakePe(StandardSymbols(), true));
    MemoryFile file{made.file};
    Table table;
    CHECK(table.state() == Table::State::kNotOpened);
    CHECK(table.Open(IoOf(file), file.bytes.size(), made.extracted.id, 0x3000) == Table::State::kOpen);
    // five symbols, one pair merged into one entry, and the end of .text
    CHECK(table.count() == 5);
    uint32_t start = 0;
    CHECK(Name(table, file, 0x1000, &start) == "WinMainCRTStartup" && start == 0x1000);
    CHECK(Name(table, file, 0x10FF, &start) == "WinMainCRTStartup" && start == 0x1000);  // the byte before the next symbol
    CHECK(Name(table, file, 0x1100, &start) == "sub_82123456" && start == 0x1100);
    CHECK(Name(table, file, 0x1101) == "sub_82123456");
    // the tool demangles; only a build with no demangler (kCanDemangle false) leaves the linker's name
    CHECK(Name(table, file, 0x1180) == (kCanDemangle ? "larecomp::crash::FrameTwo(int volatile*)" : "_ZN8larecomp5crash8FrameTwoEPVi"));
    CHECK(Name(table, file, 0x1200) == "alias_global");  // the global name of the pair
    CHECK(Name(table, file, 0x12FF) == "alias_global");
    CHECK(Name(table, file, 0x1300) == "<none>");        // the end of .text: nothing is named from there on
    CHECK(Name(table, file, 0x2010) == "<none>");        // data
    CHECK(Name(table, file, 0x0FFF) == "<none>");        // before the first symbol
    CHECK(Name(table, file, 0) == "<none>");
    CHECK(Name(table, file, 0xFFFFFFFFu) == "<none>");

    // a small buffer cuts the name, it does not overrun
    char small[6];
    CHECK(table.Lookup(IoOf(file), 0x1100, small, sizeof(small), nullptr));
    CHECK(std::strcmp(small, "sub_8") == 0);
    CHECK(!table.Lookup(IoOf(file), 0x1100, small, 1, nullptr));
    CHECK(!table.Lookup(IoOf(file), 0x1100, nullptr, 10, nullptr));

    // a lookup is a handful of reads, not a pass over the file
    file.reads = 0;
    (void)Name(table, file, 0x1100);
    CHECK(file.reads <= 6);

    // a read that fails halfway is "no name"
    for (int ok_reads = 0; ok_reads < 3; ++ok_reads) {  // the lookup makes three reads
        file.reads = 0;
        file.fail_after = ok_reads;
        CHECK(Name(table, file, 0x1100) == "<none>");
    }
    file.fail_after = -1;
    CHECK(Name(table, file, 0x1100) == "sub_82123456");
}

void TestCutNames() {
    CHECK(CutName("short") == "short");
    std::string longName(300, 'x');
    const std::string cut = CutName(longName);
    CHECK(cut.size() == kMaxNameBytes && cut.substr(cut.size() - 3) == "...");
    // a cut never ends inside a multi-byte character
    std::string wide;
    for (int i = 0; i < 200; ++i) wide += "\xC3\xA9";  // e acute, two bytes
    const std::string wideCut = CutName(wide);
    CHECK(wideCut.size() <= kMaxNameBytes && wideCut.substr(wideCut.size() - 3) == "...");
    const std::string body = wideCut.substr(0, wideCut.size() - 3);
    CHECK(!body.empty() && body.size() % 2 == 0);
    std::string shifted = "x" + wide;  // the cut now falls between the two bytes of a character
    const std::string shiftedCut = CutName(shifted);
    CHECK(shiftedCut.size() <= kMaxNameBytes && (shiftedCut.size() - 3 - 1) % 2 == 0);
    // a name that fills the file's last bytes without a NUL: the lookup stops at the end of the names, not past it
    std::vector<Symbol> symbols{{0x1000, std::string(40, 'a'), true}};
    std::vector<Section> sections{{0x1000, 0x100, true}};
    auto file = BuildFile(symbols, sections, ImageId{});
    {
        // the header says the names end before the NUL: the lookup stops there, it does not read on
        auto cutNames = file;
        Put32(cutNames, 44, 10);
        MemoryFile memory{cutNames};
        Table table;
        CHECK(table.Open(IoOf(memory), memory.bytes.size(), ImageId{}, 0x3000) == Table::State::kOpen);
        CHECK(Name(table, memory, 0x1000) == std::string(10, 'a'));
    }
    file.pop_back();  // the NUL: the file is one byte short of the header's size
    MemoryFile memory{file};
    Table table;
    CHECK(table.Open(IoOf(memory), memory.bytes.size(), ImageId{}, 0x3000) == Table::State::kNotATable);
}

void TestFallbacks() {
    Made made = MakeFile(MakePe(StandardSymbols(), true));
    const ImageId id = made.extracted.id;
    auto open = [&](const std::vector<uint8_t>& bytes, const ImageId& expected, uint32_t image_size = 0x3000) {
        MemoryFile file{bytes};
        Table table;
        const auto state = table.Open(IoOf(file), file.bytes.size(), expected, image_size);
        char text[64];
        const bool named = table.Lookup(IoOf(file), 0x1100, text, sizeof(text), nullptr);
        return std::make_pair(state, named);
    };
    CHECK(open(made.file, id) == std::make_pair(Table::State::kOpen, true));

    // the file of another build: not used, even though it reads fine
    ImageId other = id;
    other.bytes[3] ^= 1;
    CHECK(open(made.file, other) == std::make_pair(Table::State::kOtherBuild, false));
    // the executable that was stripped after the names were made from it is smaller (the debug sections at the end of the
    // image are gone): the same build; an image that ends before the code the names are for is not
    CHECK(open(made.file, id, 0x1300) == std::make_pair(Table::State::kOpen, true));
    CHECK(open(made.file, id, 0x5000) == std::make_pair(Table::State::kOpen, true));
    CHECK(open(made.file, id, 0x12FF) == std::make_pair(Table::State::kOtherBuild, false));

    // no file, an empty file, a short file, a file that is not ours
    Table none;
    char text[16];
    CHECK(!none.Lookup(Io{}, 0x1100, text, sizeof(text), nullptr));
    CHECK(open({}, id).first == Table::State::kNotATable);
    CHECK(open(std::vector<uint8_t>(10, 0), id).first == Table::State::kNotATable);
    CHECK(open(std::vector<uint8_t>(4096, 0x5A), id).first == Table::State::kNotATable);
    MemoryFile closed{made.file};
    Table without_io;
    CHECK(without_io.Open(EmptyIo(), closed.bytes.size(), id, 0x3000) == Table::State::kNotATable);

    // an open table asked through an Io with no read callback: no name, and no call of a null function
    MemoryFile opened{made.file};
    Table open_table;
    CHECK(open_table.Open(IoOf(opened), opened.bytes.size(), id, 0x3000) == Table::State::kOpen);
    CHECK(!open_table.Lookup(EmptyIo(), 0x1100, text, sizeof(text), nullptr));
    CHECK(open_table.Lookup(IoOf(opened), 0x1100, text, sizeof(text), nullptr));

    // every kind of damage in the header
    auto damaged = [&](auto change) {
        auto bytes = made.file;
        change(bytes);
        return open(bytes, id);
    };
    CHECK(damaged([](auto& b) { b[0] = 'X'; }).first == Table::State::kNotATable);                      // magic
    CHECK(damaged([](auto& b) { Put32(b, 8, 2); }).first == Table::State::kNotATable);                  // version
    CHECK(damaged([](auto& b) { Put32(b, 12, 80); }).first == Table::State::kNotATable);                // header size
    CHECK(damaged([](auto& b) { Put32(b, 32, 0); }).first == Table::State::kNotATable);                 // no entries
    CHECK(damaged([](auto& b) { Put32(b, 32, 0x7FFFFFFF); }).first == Table::State::kNotATable);        // entries past the file
    CHECK(damaged([](auto& b) { Put32(b, 36, 8); }).first == Table::State::kNotATable);                 // entries inside the header
    CHECK(damaged([](auto& b) { Put32(b, 44, 0x7FFFFFFF); }).first == Table::State::kNotATable);        // names past the file
    CHECK(damaged([](auto& b) { b.resize(b.size() - 3); }).first == Table::State::kNotATable);          // cut short
    // an entry that points outside the names blob names nothing (and reads nothing)
    {
        auto bytes = made.file;
        Put32(bytes, kHeaderBytes + 4, 0x00FFFFF0);  // the first entry's name
        Put32(bytes, kHeaderBytes + 12, 0x00FFFFF0);
        Put32(bytes, kHeaderBytes + 20, 0x00FFFFF0);
        Put32(bytes, kHeaderBytes + 28, 0x00FFFFF0);
        Put32(bytes, kHeaderBytes + 36, 0x00FFFFF0);
        MemoryFile file{bytes};
        Table table;
        CHECK(table.Open(IoOf(file), file.bytes.size(), id, 0x3000) == Table::State::kOpen);
        CHECK(Name(table, file, 0x1100) == "<none>");
        CHECK(Name(table, file, 0x1000) == "<none>");
    }
    // an empty name is no name
    {
        auto bytes = made.file;
        Header h;
        std::memcpy(&h, bytes.data(), sizeof(h));
        bytes[h.names_offset] = 0;  // the first name becomes ""
        MemoryFile file{bytes};
        Table table;
        CHECK(table.Open(IoOf(file), file.bytes.size(), id, 0x3000) == Table::State::kOpen);
        CHECK(Name(table, file, 0x1000) == "<none>");
        CHECK(Name(table, file, 0x1100) == "sub_82123456");
    }
}

void TestSorting() {
    // symbols given in any order, with repeats, come out sorted with one entry for each address
    std::vector<Symbol> symbols{
        {0x1500, "c", false}, {0x1100, "a_local", false}, {0x1100, "a_global", true}, {0x1300, "b", false}, {0x1100, "a_local2", false},
    };
    std::vector<Section> sections{{0x1000, 0x1000, true}, {0x3000, 0x100, false}};
    auto file = BuildFile(symbols, sections, ImageId{});
    MemoryFile memory{file};
    Table table;
    CHECK(table.Open(IoOf(memory), memory.bytes.size(), ImageId{}, 0x4000) == Table::State::kOpen);
    CHECK(table.count() == 4);  // a, b, c and the end of the code section; the data section has no sentinel
    CHECK(Name(table, memory, 0x1100) == "a_global");
    CHECK(Name(table, memory, 0x1400) == "b");
    CHECK(Name(table, memory, 0x1FFF) == "c");
    CHECK(Name(table, memory, 0x2000) == "<none>");
    // a function and its import-style twin share an address: the plain name is kept, whichever the symbol table lists first
    std::vector<Symbol> twins{{0x1200, "__imp__rex_sub_82130008", true}, {0x1200, "rex_sub_82130008", true},
                              {0x1300, "plain", true}, {0x1300, "__imp_plain", true},
                              {0x1400, "__imp_only_alias", true}, {0x1400, "__imp_local_alias", false},
                              {0x1500, "local_name", false}, {0x1500, "__imp_global_alias", true}};
    auto twinFile = BuildFile(twins, sections, ImageId{});
    MemoryFile twinMemory{twinFile};
    Table twinTable;
    CHECK(twinTable.Open(IoOf(twinMemory), twinMemory.bytes.size(), ImageId{}, 0x4000) == Table::State::kOpen);
    CHECK(Name(twinTable, twinMemory, 0x1200) == "rex_sub_82130008");
    CHECK(Name(twinTable, twinMemory, 0x1300) == "plain");
    CHECK(Name(twinTable, twinMemory, 0x1400) == "__imp_only_alias");  // all are aliases: the global one
    CHECK(Name(twinTable, twinMemory, 0x1500) == "local_name");        // a plain local name beats an alias that is global
    // two code sections that touch: the symbol of the second wins over the first one's end
    std::vector<Symbol> touching{{0x1000, "first", true}, {0x2000, "second", true}};
    std::vector<Section> two{{0x1000, 0x1000, true}, {0x2000, 0x1000, true}};
    auto touchingFile = BuildFile(touching, two, ImageId{});
    MemoryFile touchingMemory{touchingFile};
    Table second;
    CHECK(second.Open(IoOf(touchingMemory), touchingMemory.bytes.size(), ImageId{}, 0x4000) == Table::State::kOpen);
    CHECK(Name(second, touchingMemory, 0x1FFF) == "first");
    CHECK(Name(second, touchingMemory, 0x2000) == "second");
    CHECK(Name(second, touchingMemory, 0x3000) == "<none>");
    // a large table is searched, not scanned
    std::vector<Symbol> many;
    for (uint32_t i = 0; i < 200000; ++i) many.push_back({0x1000 + i * 16, "f" + std::to_string(i), false});
    std::vector<Section> wide{{0x1000, 200000 * 16, true}};
    auto bigFile = BuildFile(many, wide, ImageId{});
    MemoryFile big{bigFile};
    Table bigTable;
    CHECK(bigTable.Open(IoOf(big), big.bytes.size(), ImageId{}, 0x4000000) == Table::State::kOpen);
    big.reads = 0;
    CHECK(Name(bigTable, big, 0x1000 + 123456 * 16 + 5) == "f123456");
    CHECK(big.reads <= 22);
}

}  // namespace

// The shaping of a name before it goes into the file (crash_symtab_names.h).
void TestNameShaping() {
    // ThinLTO's suffix: dropped from ".llvm." and digits to the end
    CHECK(WithoutLtoSuffix("rex_sub_82135DC0.llvm.1234567890123456789") == "rex_sub_82135DC0");
    CHECK(WithoutLtoSuffix("a.llvm.1.llvm.22") == "a.llvm.1");  // the last one only
    // names that only look like it are kept
    CHECK(WithoutLtoSuffix("a.llvm.") == "a.llvm.");              // no digits
    CHECK(WithoutLtoSuffix("a.llvm.12x") == "a.llvm.12x");        // not only digits
    CHECK(WithoutLtoSuffix("a.llvm.x12") == "a.llvm.x12");
    CHECK(WithoutLtoSuffix("llvm.123") == "llvm.123");            // no dot before it
    CHECK(WithoutLtoSuffix(".llvm.5") == ".llvm.5");              // nothing would be left
    CHECK(WithoutLtoSuffix("a_llvm_123") == "a_llvm_123");
    CHECK(WithoutLtoSuffix("a.llvm.12 (x)") == "a.llvm.12 (x)");
    CHECK(WithoutLtoSuffix("") == "");
    // names that are not C++ stay as they are
    CHECK(Readable("rex_sub_82135DC0") == "rex_sub_82135DC0");
    CHECK(Readable("memcpy.llvm.4242") == "memcpy");
    CHECK(Readable("_Z") == "_Z");
    CHECK(Readable("_Zxx_not_a_name") == "_Zxx_not_a_name");  // the demangler refuses it: kept
    CHECK(Readable("_start") == "_start");
    if (kCanDemangle) {
        CHECK(Readable("_ZN8larecomp5crash8FrameTwoEPVi") == "larecomp::crash::FrameTwo(int volatile*)");
        CHECK(Readable("_ZN12_GLOBAL__N_113TestWriteNullEv.llvm.1234567890") == "(anonymous namespace)::TestWriteNull()");
        // the demangled name is not the mangled one: a name left mangled fails here
        CHECK(Readable("_ZN8larecomp5crash8FrameTwoEPVi") != "_ZN8larecomp5crash8FrameTwoEPVi");
        CHECK(FileName("_ZN8larecomp5crash8FrameTwoEPVi.llvm.77").find("llvm") == std::string::npos);
        CHECK(FileName(std::string("_ZN") + std::string("8larecomp") + "5crash8FrameTwoEPVi").rfind("larecomp::crash", 0) == 0);
    } else {
        // Only the MinGW build writes the names file, and it has a demangler; this build has no use for the checks.
        std::printf("no demangler in this build: the demangling checks belong to the MinGW build\n");
    }
    // the file's name is cut at kMaxNameBytes after shaping
    CHECK(FileName(std::string(400, 'a')).size() <= kMaxNameBytes);
}

int main() {
    TestExtract();
    TestIds();
    TestLookup();
    TestCutNames();
    TestNameShaping();
    TestFallbacks();
    TestSorting();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}

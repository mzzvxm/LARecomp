// Decal format, pictures and library, without the game.
//   larecomp_decal_library_test [<shape .phys> <icon .phys>]
// The two files, if given, are the unpacked physical bytes of a shape and an icon the
// game ships: the tiling is then checked against the game's own levels.

#include <atomic>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <random>
#include <thread>

#include "decal_image.h"
#include "decal_library.h"

namespace fs = std::filesystem;
using namespace larecomp::decals;

static int g_checks = 0, g_failed = 0;
#define CHECK(x)                                                   \
    do {                                                           \
        ++g_checks;                                                \
        if (!(x)) {                                                \
            ++g_failed;                                            \
            std::printf("FAILED line %d: %s\n", __LINE__, #x);     \
        }                                                          \
    } while (0)

static Bytes Tga(uint32_t w, uint32_t h, const std::function<uint32_t(uint32_t, uint32_t)>& rgba) {
    Bytes out(18, 0);
    out[2] = 2;
    out[12] = uint8_t(w); out[13] = uint8_t(w >> 8);
    out[14] = uint8_t(h); out[15] = uint8_t(h >> 8);
    out[16] = 32;
    out[17] = 0x28;
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t c = rgba(x, y);
            out.push_back(uint8_t(c >> 8)); out.push_back(uint8_t(c >> 16));
            out.push_back(uint8_t(c >> 24)); out.push_back(uint8_t(c));
        }
    return out;
}
static void Write(const fs::path& p, const Bytes& b) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
}
static Bytes Read(const char* p) {
    std::ifstream f(p, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(f), {});
}

// Reads a level back out of tiled bytes.
static Bytes Untile(const uint8_t* tex, uint32_t level) {
    const uint32_t n = (kSide >> level) / 4;
    Bytes out(size_t(n) * n * kBlock);
    for (uint32_t y = 0; y < n; ++y)
        for (uint32_t x = 0; x < n; ++x)
            CopyBlockSwapped(tex + ShapeBlockOffset(level, x, y), out.data() + (size_t(y) * n + x) * kBlock);
    return out;
}
static double AlphaDistance(const Bytes& a, const Bytes& b) {
    double sum = 0;
    for (size_t i = 3; i < a.size(); i += 4) sum += std::abs(int(a[i]) - int(b[i]));
    return sum / (a.size() / 4);
}

int main(int argc, char** argv) {
    // Every block has a place of its own.
    {
        std::vector<int> used(kShapeBytes / kBlock);
        bool inside = true;
        for (uint32_t l = 0; l < kShapeLevels; ++l)
            for (uint32_t y = 0; y < (kSide >> l) / 4; ++y)
                for (uint32_t x = 0; x < (kSide >> l) / 4; ++x) {
                    const size_t at = ShapeBlockOffset(l, x, y);
                    if (at + kBlock > kShapeBytes) inside = false;
                    else ++used[at / kBlock];
                }
        CHECK(inside);
        CHECK(*std::max_element(used.begin(), used.end()) == 1);
    }
    // Packing.
    {
        std::mt19937 rng(7);
        for (int mode = 0; mode < 4; ++mode) {
            Bytes in(kPictureBytes), out;
            for (size_t i = 0; i < in.size(); ++i)
                in[i] = mode == 0 ? 0 : mode == 1 ? uint8_t(rng()) : mode == 2 ? uint8_t(i / 16 / 3) : uint8_t((i / 4096) % 2 ? rng() : 9);
            const Bytes packed = PackBlocks(in.data(), in.size());
            CHECK(packed.size() <= MaxPackedBytes(in.size()));
            CHECK(UnpackBlocks(packed.data(), packed.size(), in.size(), out) && out == in);
            CHECK(!UnpackBlocks(packed.data(), packed.size() - 1, in.size(), out));
            CHECK(!UnpackBlocks(packed.data(), packed.size(), in.size() - 16, out));
        }
        for (int i = 0; i < 20000; ++i) {  // anything at all may arrive
            Bytes junk(rng() % 600), out;
            for (auto& b : junk) b = uint8_t(rng());
            CHECK(!UnpackBlocks(junk.data(), junk.size(), kPictureBytes, out));
        }
    }
    // A picture keeps its proportions and its clear margin.
    Bytes picture;
    std::string error;
    {
        const Bytes wide = Tga(300, 100, [](uint32_t x, uint32_t) { return x < 150 ? 0xFF0000FFu : 0x0000FFFFu; });
        CHECK(PictureFromFile(wide, picture, error));
        CHECK(picture.size() == kPictureBytes);
        Bytes rgba;
        DecodeBc3(picture.data(), kSide, kSide, rgba);
        const auto at = [&](int x, int y) { return rgba.data() + (size_t(y) * kSide + x) * 4; };
        CHECK(at(100, 256)[0] > 240 && at(100, 256)[2] < 10 && at(100, 256)[3] > 250);
        CHECK(at(400, 256)[2] > 240 && at(400, 256)[0] < 10);
        CHECK(at(256, 100)[3] == 0 && at(256, 420)[3] == 0);
        CHECK(at(0, 256)[3] == 0 && at(511, 256)[3] == 0);
        CHECK(!PictureFromFile(Bytes{1, 2, 3, 4}, picture, error));
        CHECK(PictureFromFile(wide, picture, error));
    }
    // The levels are the same picture, smaller; the .dds gives the same bytes back.
    {
        Bytes tex, again;
        CHECK(BuildTex(picture, tex) && tex.size() == kTexBytes);
        CHECK(Untile(tex.data(), 0) == picture);
        Bytes small;
        DecodeBc3(Untile(tex.data(), 3).data(), 64, 64, small);
        CHECK(small[(32 * 64 + 12) * 4] > 240 && small[(32 * 64 + 50) * 4 + 2] > 240 && small[(5 * 64 + 32) * 4 + 3] == 0);
        CHECK(PictureFromFile(PictureToDds(picture), again, error) && again == picture);
        CHECK(PlaceholderPicture().size() == kPictureBytes);
    }
    // Against the game's own files.
    if (argc > 2) {
        const Bytes shape = Read(argv[1]), icon = Read(argv[2]);
        CHECK(shape.size() == kShapeBytes && icon.size() == kIconBytes);
        if (shape.size() == kShapeBytes) {
            Bytes tex;
            CHECK(BuildTex(Untile(shape.data(), 0), tex));
            for (uint32_t l = 1; l < kShapeLevels; ++l) {
                Bytes theirs, ours;
                DecodeBc3(Untile(shape.data(), l).data(), kSide >> l, kSide >> l, theirs);
                DecodeBc3(Untile(tex.data(), l).data(), kSide >> l, kSide >> l, ours);
                const double d = AlphaDistance(theirs, ours);
                std::printf("level %u: mean alpha difference %.2f\n", l, d);
                CHECK(d < 12.0);
            }
        }
    }
    // The library.
    const fs::path root = fs::temp_directory_path() / "larecomp_decal_library_test";
    fs::remove_all(root);
    {
        int warnings = 0;
        const auto log = [&](bool warning, const std::string&) { warnings += warning; };
        const auto solid = [](uint32_t c) { return Tga(64, 64, [c](uint32_t, uint32_t) { return c; }); };
        Library lib(root / "decals", root / "data", log);
        lib.Load();
        CHECK(!lib.Scan() && lib.Listed().empty());
        Write(root / "decals/a.tga", solid(0xFF0000FF));
        Write(root / "decals/sub/b.tga", solid(0x00FF00FF));
        CHECK(lib.Scan() && lib.Listed().size() == 2);
        CHECK(!lib.Scan());
        Decal a, b, d;
        CHECK(lib.ByIndex(100, a) && lib.ByIndex(101, b) && a.hash != b.hash && a.wire != b.wire);
        CHECK(IsWireShape(a.wire) && lib.store().Tex(a.hash) && lib.store().Packed(a.hash));
        // The same picture again is not another decal.
        Write(root / "decals/copy.tga", solid(0xFF0000FF));
        lib.Scan();
        CHECK(lib.Listed().size() == 2);
        fs::remove(root / "decals/copy.tga");
        // Gone from the editor, still there for the cars; the next picture gets a new number.
        fs::remove(root / "decals/a.tga");
        CHECK(lib.Scan() && lib.Listed().size() == 1 && lib.ByIndex(100, d) && !d.listed && lib.store().Tex(d.hash));
        Write(root / "decals/c.tga", solid(0x0000FFFF));
        CHECK(lib.Scan() && lib.ByIndex(102, d) && d.file == "c.tga");
        // Back under another name: the old number.
        Write(root / "decals/a2.tga", solid(0xFF0000FF));
        CHECK(lib.Scan() && lib.ByIndex(100, d) && d.listed && d.file == "a2.tga");
        // Edited in place: the same number, another picture.
        std::vector<uint32_t> changed;
        Write(root / "decals/c.tga", Tga(64, 32, [](uint32_t, uint32_t) { return 0xFFFFFFFFu; }));
        CHECK(lib.Scan(&changed) && changed == std::vector<uint32_t>{102});
        // A new run reads the same numbers.
        Library lib2(root / "decals", root / "data", log);
        lib2.Load();
        CHECK(!lib2.Scan() && lib2.Listed().size() == 3);
        CHECK(lib2.ByIndex(100, d) && d.wire == a.wire && d.hash == a.hash);
        // Someone else's.
        CHECK(lib2.Save(picture, "Fulano / 1", d) && d.index == 103 && d.listed && d.hash == HashBytes(picture.data(), picture.size()));
        Decal twice;
        CHECK(lib2.Save(picture, "outro", twice) && twice.index == 103 && lib2.Listed().size() == 4);
        CHECK(warnings == 0);
        Write(root / "decals/bad.png", Bytes{1, 2, 3});
        CHECK(!lib2.Scan() && warnings == 1);
        CHECK(!lib2.Scan() && warnings == 1);
        // A damaged index: a copy is kept and what was read stays.
        {
            std::ofstream f(root / "data/library.txt", std::ios::app);
            f << "rubbish\n";
        }
        Library lib3(root / "decals", root / "data", log);
        lib3.Load();
        CHECK(warnings == 2 && lib3.Listed().size() == 4 && fs::exists(root / "data/library.txt.damaged"));
    }
    // The decals window: add, rename, replace, delete.
    {
        const auto solid = [](uint32_t c) { return Tga(64, 64, [c](uint32_t, uint32_t) { return c; }); };
        const fs::path in = root / "from", dir = root / "w/decals";
        Write(in / "red.tga", solid(0xFF0000FF));
        Write(in / "again/red.tga", solid(0xFF00FFFF));
        Write(in / "copy of red.tga", solid(0xFF0000FF));
        Write(in / "green.TGA", solid(0x00FF00FF));
        Write(in / "text.png", Bytes{1, 2, 3});
        Write(in / "notes.txt", Bytes{1, 2, 3});
        int removed = 0;
        const Library::RemoveFile gone = [&](const fs::path& p) {
            ++removed;
            return fs::remove(p);
        };
        const Library::RemoveFile refuse = [](const fs::path&) { return false; };
        using Added = Library::Added;
        using Renamed = Library::Renamed;
        Library lib(dir, root / "w/data", [](bool, const std::string&) {});
        lib.Load();
        Decal red, pink, green, d;
        CHECK(lib.Add(in / "red.tga", red) == Added::kYes && red.listed && red.file == "red.tga" && fs::exists(dir / "red.tga"));
        CHECK(lib.Add(in / "copy of red.tga", d) == Added::kAlready && d.index == red.index && lib.Listed().size() == 1);
        CHECK(!fs::exists(dir / "copy of red.tga"));
        CHECK(lib.Add(in / "again/red.tga", pink) == Added::kYes && pink.file == "red (2).tga" && pink.index != red.index);
        CHECK(lib.Add(in / "green.TGA", green) == Added::kYes && green.file == "green.TGA");
        CHECK(lib.Add(in / "text.png", d) == Added::kNotPicture && lib.Add(in / "notes.txt", d) == Added::kNotPicture);
        CHECK(lib.Add(in / "missing.png", d) == Added::kNotPicture && lib.Listed().size() == 3);
        CHECK(!lib.Scan());  // nothing the scan has to put right

        CHECK(lib.Rename(red.index, "  my: decal?. ") == Renamed::kYes);
        CHECK(lib.ByIndex(red.index, d) && d.file == "my decal.tga" && d.wire == red.wire && fs::exists(dir / "my decal.tga"));
        CHECK(lib.Rename(red.index, "red (2)") == Renamed::kTaken && lib.Rename(red.index, " ..") == Renamed::kBadName);
        CHECK(lib.Rename(red.index, "CON") == Renamed::kYes && lib.ByIndex(red.index, d) && d.file == "_CON.tga");
        CHECK(lib.Rename(red.index, "a.b") == Renamed::kYes && lib.ByIndex(red.index, d) && d.file == "a.b.tga");
        CHECK(lib.Rename(red.index, "A.B") == Renamed::kYes && lib.ByIndex(red.index, d) && d.file == "A.B.tga");
        CHECK(!lib.Scan() && lib.Listed().size() == 3);

        // Another picture, the same number; the scan has nothing to add.
        std::vector<uint32_t> changed;
        lib.Scan(&changed);
        changed.clear();
        Write(in / "blue.dds", PictureToDds(picture));
        CHECK(lib.Replace(red.index, in / "copy of red.tga", gone) == Added::kYes && removed == 0);
        CHECK(lib.Replace(red.index, in / "green.TGA", gone) == Added::kAlready && removed == 0);
        CHECK(lib.Replace(red.index, in / "text.png", gone) == Added::kNotPicture && removed == 0);
        CHECK(lib.Replace(red.index, in / "blue.dds", refuse) == Added::kDisk && lib.ByIndex(red.index, d) && d.hash == red.hash);
        CHECK(lib.Replace(red.index, in / "blue.dds", gone) == Added::kYes && removed == 1);
        CHECK(lib.ByIndex(red.index, d) && d.file == "A.B.dds" && d.hash == HashBytes(picture.data(), picture.size()) && d.listed);
        CHECK(IsWireShape(d.wire) && lib.store().Tex(d.hash));
        CHECK(!lib.Scan(&changed) && changed == std::vector<uint32_t>{red.index});
        changed.clear();
        CHECK(!lib.Scan(&changed) && changed.empty());
        size_t files = 0;
        for (const auto& f : fs::directory_iterator(dir)) files += f.is_regular_file();
        CHECK(files == 3);

        // Deleted with its copies, or not at all; the cars keep it.
        Write(dir / "sub/copy.dds", PictureToDds(picture));
        lib.Scan();
        CHECK(lib.Listed().size() == 3 && !lib.Remove(red.index, refuse) && lib.Listed().size() == 3);
        CHECK(lib.Remove(red.index, gone) && removed == 3 && lib.Listed().size() == 2);
        CHECK(!lib.Scan() && !lib.Remove(red.index, gone));
        CHECK(lib.ByIndex(red.index, d) && !d.listed && lib.store().Tex(d.hash));
        // Added again: the old number, so it is the one on the cars.
        CHECK(lib.Add(in / "blue.dds", d) == Added::kYes && d.index == red.index);
        Library lib2(dir, root / "w/data", [](bool, const std::string&) {});
        lib2.Load();
        CHECK(!lib2.Scan() && lib2.Listed().size() == 3);

        // While someone draws the list.
        std::atomic<bool> stop{false};
        std::thread reader([&] {
            Decal r;
            while (!stop) {
                for (const Decal& l : lib.Listed()) lib.ByIndex(l.index, r);
                lib.ByHash(red.hash, r);
            }
        });
        for (uint32_t i = 0; i < 12; ++i) {
            const std::string name = "n" + std::to_string(i) + ".tga";
            Write(in / name, solid(0x102030FFu + (i << 28)));
            CHECK(lib.Add(in / name, d) == Added::kYes);
            CHECK(lib.Rename(d.index, "r" + std::to_string(i)) == Renamed::kYes);
            if (i % 2) CHECK(lib.Remove(d.index, gone));
        }
        stop = true;
        reader.join();
        CHECK(lib.Listed().size() == 9);
    }
    // What the window draws.
    {
        Preview p;
        CHECK(MakePreview(picture, 100, 100, p) && p.width == 100 && p.height >= 32 && p.height <= 36 &&
              p.rgba.size() == size_t(p.width) * p.height * 4);
        CHECK(p.rgba[3] > 200 && p.rgba[0] > 200 && p.rgba[(p.width - 1) * 4 + 2] > 200);
        CHECK(MakePreview(picture, 9999, 9999, p) && p.width > 500 && p.width <= 512);
        CHECK(!MakePreview(Bytes(kPictureBytes), 100, 100, p) && !MakePreview(Bytes(16), 100, 100, p));
        uint32_t w = 0, h = 0;
        CHECK(PictureSize(PictureToDds(picture), w, h) && w == 512 && h == 512);
        CHECK(PictureSize(Tga(300, 100, [](uint32_t, uint32_t) { return 0xFFFFFFFFu; }), w, h) && w == 300 && h == 100);
        CHECK(!PictureSize(Bytes{1, 2, 3}, w, h));
    }
    // The cache: oldest out first, never one in use.
    {
        PictureStore store(root / "cache");
        std::vector<Hash> hashes;
        for (int i = 0; i < 5; ++i) {
            Bytes p = picture;
            p[0] = uint8_t(i + 1);
            Hash h{};
            CHECK(store.Put(p, h));
            fs::last_write_time(root / "cache" / (ToHex(h) + ".dcl"),
                                fs::file_time_type::clock::now() - std::chrono::hours(10 - i));
            hashes.push_back(h);
        }
        std::ofstream(root / "cache/notes.txt") << "mine";
        const uint64_t one = store.Size() / 5;
        CHECK(store.Trim(one * 3 + one / 2, {hashes[0]}) == 2);
        CHECK(store.Has(hashes[0]) && !store.Has(hashes[1]) && !store.Has(hashes[2]) && store.Has(hashes[3]));
        CHECK(store.Trim(0, {}) == 3 && fs::exists(root / "cache/notes.txt"));
    }
    // Cars.
    {
        SheetLayer l;
        l.surface = 2;
        for (size_t i = 0; i < kLayerBytes; ++i) l.bytes[i] = uint8_t(i * 3);
        SheetLayer turned = l, moved = l;
        turned.bytes[14] ^= 1;
        moved.bytes[4] ^= 1;
        CHECK(FingerprintOf({l}) == FingerprintOf({turned}));
        CHECK(FingerprintOf({l}) != FingerprintOf({moved}));
        CHECK(FingerprintOf({l}) != FingerprintOf({l, l}));
        CHECK(!SheetValid({}) && SheetValid({{23000, {}}}) && !SheetValid({{23000, {}}, {23000, {}}}) && !SheetValid({{9100, {}}}));
        Hash h{}, back{};
        h[0] = 0xAB;
        CHECK(FromHex(ToHex(h), back) && back == h && !FromHex("zz", back));
    }
    fs::remove_all(root);
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

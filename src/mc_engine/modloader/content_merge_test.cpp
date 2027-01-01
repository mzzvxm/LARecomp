// Check of content_merge.h, no game needed. With arguments it merges real files
// instead: <kind: strtbl|samples> <stock or -> <under> <over> <out>.
#include "content_merge.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>
#include <utility>

namespace {

using mc::modloader::merge::Bytes;

int g_failures = 0;
int g_checks = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAILED: %s\n", what);
    }
}

void Put32(Bytes& out, uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) out.push_back(static_cast<uint8_t>(value >> shift));
}

// A table with two languages, the second one empty, and one key per entry.
// An entry's text is one UTF-16 unit and the NUL.
Bytes Table(const std::vector<std::pair<uint32_t, char>>& entries) {
    Bytes keys;
    for (const auto& [hash, text] : entries) {
        const std::string key = "k" + std::to_string(hash);
        Put32(keys, static_cast<uint32_t>(key.size()));
        keys.insert(keys.end(), key.begin(), key.end());
        keys.push_back(0);
    }
    Bytes block;
    Put32(block, static_cast<uint32_t>(entries.size()));
    for (const auto& [hash, text] : entries) {
        Put32(block, hash);
        block.insert(block.end(), {0, 0});
        Put32(block, 1);
        block.push_back('f');
        Put32(block, 2);
        block.insert(block.end(), {static_cast<uint8_t>(text), 0, 0, 0});
        block.insert(block.end(), 10, 0);
    }
    Bytes out;
    const uint32_t first = 4 + 8 + 8 + static_cast<uint32_t>(keys.size());
    Put32(out, 2);
    Put32(out, first);
    Put32(out, first + static_cast<uint32_t>(block.size()));
    Put32(out, 0x200);
    Put32(out, static_cast<uint32_t>(entries.size()));
    out.insert(out.end(), keys.begin(), keys.end());
    out.insert(out.end(), block.begin(), block.end());
    return out;
}

Bytes Text(const char* text) { return Bytes(text, text + std::strlen(text)); }

bool ReadFile(const char* path, Bytes& out) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    out.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    return true;
}

int MergeFiles(char** argv) {
    namespace merge = mc::modloader::merge;
    Bytes stock, under, over, out;
    const bool have_stock = std::strcmp(argv[2], "-") != 0;
    if ((have_stock && !ReadFile(argv[2], stock)) || !ReadFile(argv[3], under) ||
        !ReadFile(argv[4], over)) {
        std::printf("cannot read the inputs\n");
        return 1;
    }
    std::string error;
    const bool ok = std::strcmp(argv[1], "strtbl") == 0
                        ? merge::MergeStringTable(have_stock ? &stock : nullptr, under, over, out,
                                                  error)
                        : merge::MergeSampleList(under, over, out, error);
    if (!ok) {
        std::printf("merge failed: %s\n", error.c_str());
        return 1;
    }
    std::ofstream(argv[5], std::ios::binary)
        .write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    namespace merge = mc::modloader::merge;
    if (argc == 6) return MergeFiles(argv);

    std::string error;
    Bytes out;

    // A table merged with itself comes back byte for byte.
    const Bytes stock = Table({{1, 'a'}, {2, 'b'}, {3, 'c'}});
    Check(merge::MergeStringTable(&stock, stock, stock, out, error) && out == stock,
          "identity merge");

    // Content changes key 1 and adds 4; the mod changes key 2 and adds 5.
    const Bytes content = Table({{1, 'D'}, {2, 'b'}, {3, 'c'}, {4, 'd'}});
    const Bytes mod = Table({{1, 'a'}, {2, 'M'}, {3, 'c'}, {5, 'e'}});
    Bytes again;
    Check(merge::MergeStringTable(&stock, content, mod, out, error), "three-way merge runs");
    Check(merge::MergeStringTable(&out, out, out, again, error) && again == out,
          "merged table parses");
    const auto has = [&](uint32_t hash, char text) {
        for (size_t i = 0; i + 21 <= out.size(); ++i) {
            if (out[i] == hash && out[i + 1] == 0 && out[i + 2] == 0 && out[i + 3] == 0 &&
                out[i + 6] == 1 && out[i + 10] == 'f' && out[i + 15] == static_cast<uint8_t>(text))
                return true;
        }
        return false;
    };
    Check(has(1, 'D'), "content's change survives the mod repeating the shipped text");
    Check(has(2, 'M'), "mod's change wins");
    Check(has(4, 'd') && has(5, 'e'), "additions of both are kept");
    Check(!has(1, 'a') && !has(2, 'b'), "no stale entry left");

    // Without a shipped table the mod wins on shared keys.
    Check(merge::MergeStringTable(nullptr, Table({{1, 'D'}, {2, 'q'}}), Table({{1, 'M'}}), out,
                                  error) &&
              has(1, 'M') && has(2, 'q'),
          "two-way merge");

    Check(!merge::MergeStringTable(nullptr, Text("junk"), stock, out, error), "junk is refused");
    Bytes cut = stock;
    cut.resize(cut.size() - 3);
    Check(!merge::MergeStringTable(nullptr, cut, stock, out, error), "cut table is refused");

    const Bytes one = Text("sample\n{\n name car_a\n mod 0\n speed 1\n}\n");
    const Bytes two =
        Text("sample\n{\n name car_b\n mod 0\n}\n\nsample\n{\n name CAR_A\n mod 0\n speed 2\n}\n");
    Check(merge::MergeSampleList(one, two, out, error), "sample merge runs");
    const std::string list(out.begin(), out.end());
    Check(list.find("car_b") != std::string::npos && list.find("speed 2") != std::string::npos &&
              list.find("speed 1") == std::string::npos,
          "samples united, same car and mod replaced");
    Check(!merge::MergeSampleList(one, Text("nonsense"), out, error), "bad list is refused");

    // Six languages with English alone: the layout FillEmptyPortuguese reads.
    {
        const Bytes two_languages = Table({{1, 'D'}});
        const size_t head = 4 + 8 + 8;
        const uint32_t grow = 4 * 4;
        const auto at = [&](size_t offset) {
            return static_cast<uint32_t>(two_languages[offset]) |
                   (static_cast<uint32_t>(two_languages[offset + 1]) << 8);
        };
        Bytes six;
        Put32(six, 6);
        Put32(six, at(4) + grow);
        for (int i = 1; i < 6; ++i) Put32(six, at(8) + grow);
        six.insert(six.end(), two_languages.begin() + 12, two_languages.begin() + head);
        six.insert(six.end(), two_languages.begin() + head, two_languages.end());
        Bytes filled, again;
        std::string why;
        const bool ran = merge::FillEmptyPortuguese(six, filled, why);
        const size_t block = two_languages.size() - at(4);
        Check(ran && filled.size() == six.size() + block &&
                  std::equal(filled.end() - block, filled.end(), six.end() - block),
              "empty pt takes the English block");
        Check(ran && !merge::FillEmptyPortuguese(filled, again, why) && why.empty(),
              "a filled pt is left alone");
        Check(!merge::FillEmptyPortuguese(two_languages, again, why) && why.empty(),
              "no pt slot, nothing to fill");
        Check(!merge::FillEmptyPortuguese(Text("junk"), again, why) && !why.empty(),
              "junk is reported");
    }

    {
        const Bytes stock = Text("tires { tir_car { a b } tir_bike { c } } rims { r1 } brakes { }");
        const Bytes first = Text("tires { } rims { m1 } brakes { }");
        const Bytes second =
            Text("tires { tir_car { a z } tir_car_stretch { } } rims { r1 m2 M1 } brakes { k }");
        Bytes tail = Text("tires\n{\n}\nrims\n{\n\tt1\n}\n");
        const std::vector<Bytes> catalog{stock, first, tail};
        std::string why;
        size_t added = 0;
        const bool ran = merge::AppendWheelEntries(catalog, second, tail, added, why);
        const std::string out(tail.begin(), tail.end());
        Check(ran && added == 4, "wheel list: brand z, tire, rim m2, brake k");
        Check(out ==
                  "tires\r\n{\r\n\ttir_car\r\n\t{\r\n\t\tz\r\n\t}\r\n\ttir_car_stretch\r\n"
                  "\t{\r\n\t}\r\n}\r\nrims\r\n{\r\n\tt1\r\n\tm2\r\n}\r\nbrakes\r\n{\r\n"
                  "\tk\r\n}\r\n",
              "wheel list: new names at the end, in the game's section order");
        const Bytes before = tail;
        Check(merge::AppendWheelEntries(catalog, second, tail, added, why) && added == 0 &&
                  tail == before,
              "wheel list: nothing is added twice");
        Bytes empty;
        Check(merge::AppendWheelEntries({}, first, empty, added, why) && added == 1,
              "wheel list: an empty tail");
        Check(!merge::AppendWheelEntries({}, Text("rims { x"), empty, added, why) && !why.empty(),
              "wheel list: an open block is reported");
    }

    {
        const Bytes list = Text(
            "tires\r\n{\r\n\ttir_car\r\n\t{\r\n\t\trims\r\n\t}\r\n}\r\nrims\r\n{\r\n\ta\r\n"
            "\tgroup { x }\r\n\tb \r\n}\r\nbrakes\r\n{\r\n\tk\r\n}\r\nutility\r\n{\r\n}\r\n");
        const std::vector<std::string> names = merge::RimNames(list);
        Check(names == std::vector<std::string>{"a", "b"},
              "rim names: the top-level block only, groups skipped");
        Bytes out;
        std::string why;
        Check(merge::ReplaceRims(list, {"b", "c"}, out, why) &&
                  std::string(out.begin(), out.end()) ==
                      "tires\r\n{\r\n\ttir_car\r\n\t{\r\n\t\trims\r\n\t}\r\n}\r\nrims\r\n{\r\n"
                      "\tb\r\n\tc\r\n}\r\nbrakes\r\n{\r\n\tk\r\n}\r\nutility\r\n{\r\n}\r\n",
              "rim names: replaced in place, the rest byte for byte");
        Check(merge::ReplaceRims(Text("rims\n{\n a\n}\n"), {}, out, why) &&
                  std::string(out.begin(), out.end()) == "rims\n{\n}\n",
              "rim names: emptied, the list's own line ends");
        Check(!merge::ReplaceRims(Text("tires { } rims { a"), {}, out, why) && !why.empty(),
              "rim names: an open block is reported");
        Check(merge::RimNames(Text("tires { }")).empty(), "rim names: none");
    }

    {
        using Names = std::vector<std::string>;
        // First run: nothing remembered, nothing moves.
        merge::RimOrder first = merge::KeepRimOrder({}, {"s1", "s2", "m1"});
        Check(first.catalog == Names{"s1", "s2", "m1"} && first.remembered == first.catalog &&
                  first.absent.empty(),
              "rim order: the first run keeps the game's order");
        // A mod taking an earlier list: its rim goes to the end.
        merge::RimOrder added = merge::KeepRimOrder(first.remembered, {"s1", "s2", "e1", "m1"});
        Check(added.catalog == Names{"s1", "s2", "m1", "e1"} && added.absent.empty(),
              "rim order: a new rim goes after the known ones");
        // Removed in the middle: the place stays, absent.
        merge::RimOrder removed = merge::KeepRimOrder(added.remembered, {"s1", "s2", "e1"});
        Check(removed.catalog == Names{"s1", "s2", "m1", "e1"} &&
                  removed.absent == Names{"m1"} && removed.remembered == added.remembered,
              "rim order: a removed rim keeps its place");
        // Removed at the end: the catalog ends before it, the name is kept.
        merge::RimOrder tail = merge::KeepRimOrder(added.remembered, {"s1", "s2", "m1"});
        Check(tail.catalog == Names{"s1", "s2", "m1"} && tail.absent.empty() &&
                  tail.remembered == added.remembered,
              "rim order: a removed last rim ends the catalog");
        // Reinstalled: back in its own place.
        merge::RimOrder back = merge::KeepRimOrder(tail.remembered, {"s1", "e1", "s2", "m1"});
        Check(back.catalog == Names{"s1", "s2", "m1", "e1"} && back.absent.empty(),
              "rim order: a reinstalled rim takes its old place");
        // After a removed last rim, a new one goes after it, not into its place.
        merge::RimOrder later = merge::KeepRimOrder(tail.remembered, {"s1", "s2", "m1", "n1"});
        Check(later.catalog == Names{"s1", "s2", "m1", "e1", "n1"} &&
                  later.absent == Names{"e1"},
              "rim order: a place is never handed to another rim");
        Check(merge::KeepRimOrder({"a", "a", ""}, {"A", "a"}).catalog == Names{"a", "A"},
              "rim order: names compare exactly and once");

        // A config written against the game's lists plus its mod's own, after
        // another mod's rims were kept ahead of the mod's.
        const Names native{"s1", "s2", "va1", "va2"};
        const Names catalog{"s1", "s2", "j1", "j2", "j3", "va1", "va2"};
        Check(merge::MoveRimIndex(native, catalog, 1) == 1, "rim index: a rim in place stays");
        Check(merge::MoveRimIndex(native, catalog, 3) == 6, "rim index: the last rim too");
        Check(merge::MoveRimIndex(native, catalog, 2) == 5,
              "rim index: a moved rim is followed by name");
        Check(merge::MoveRimIndex(native, catalog, 4) == merge::kRimByName,
              "rim index: past the author's catalog is the car's own, not another wheel");
        Check(merge::MoveRimIndex(native, {"s1", "s2", "va1"}, 3) == merge::kRimByName,
              "rim index: a rim no longer installed falls back to the car's own");
    }

    {
        // The streamables list: new names before the closing brace, none twice.
        const std::string base =
            "Resources \r\n{ \r\nbinka0 \r\ngarage\\dyntextures\\showroom\\sh_a \r\n} \r\n";
        Bytes out;
        size_t added = 0;
        std::string error;
        const bool ok = merge::AddStreamableNames(
            Bytes(base.begin(), base.end()),
            {"garage\\dyntextures\\showroom\\sh_b", "garage\\dyntextures\\showroom\\SH_A"}, out, added,
            error);
        const std::string got(out.begin(), out.end());
        Check(ok && added == 1, "streamables: one new name, a listed one not repeated");
        Check(got == "Resources \r\n{ \r\nbinka0 \r\ngarage\\dyntextures\\showroom\\sh_a \r\n"
                     "garage\\dyntextures\\showroom\\sh_b \r\n} \r\n",
              "streamables: inserted before the brace, in the file's own style");
        Bytes again;
        merge::AddStreamableNames(out, {"garage\\dyntextures\\showroom\\sh_b"}, again, added, error);
        Check(added == 0 && again == out, "streamables: adding twice changes nothing");
        const std::string unclosed = "Resources\n{\nx\n";
        Check(!merge::AddStreamableNames(Bytes(unclosed.begin(), unclosed.end()), {"y"}, out, added,
                                         error),
              "streamables: a list with no closing brace is refused");

        // Two mods with a list of their own, and another mod's pictures.
        const auto list = [](const std::string& text) { return Bytes(text.begin(), text.end()); };
        const std::vector<Bytes> mine = {list("Resources\n{\nbroken\n"), list("Resources\n{\n  vinyl_a \n}\n"),
                                         list("Resources\n{\nVINYL_A\nvinyl_b\n}\nafter\n")};
        size_t used = 9;
        const bool combined = merge::CombineStreamables(mine, {"car_photo", "vinyl_b"}, out, used, added, error);
        Check(combined && used == 1 && added == 3, "streamables: the first list that can be added to is used");
        Check(std::string(out.begin(), out.end()) == "Resources\n{\n  vinyl_a \nbroken \nvinyl_b \ncar_photo \n}\n",
              "streamables: the other lists' names and the pictures, none twice");
        Check(!merge::CombineStreamables({mine[0]}, {"car_photo"}, out, used, added, error) &&
                  !merge::CombineStreamables({}, {"car_photo"}, out, used, added, error),
              "streamables: no list that can be added to");
    }

    {
        // The hash a shipped mod's table holds for this key.
        Check(merge::StringKeyHash("whl_am_TIS_02") == 0x1A39F46C, "names: the game's hash");
        const Bytes first = merge::BuildStringTable({{"whl_am_a", u"First"}, {"whl_am_b", u"B"}});
        const Bytes second = merge::BuildStringTable({{"whl_am_a", u"Second"}, {"whl_am_c", u"C"}});
        std::set<uint32_t> keys;
        Check(merge::StringKeys(first, keys, error) && keys.size() == 2 &&
                  keys.contains(merge::StringKeyHash("whl_am_b")), "names: keys");
        Check(merge::StringText(first, "whl_am_a") == u"First", "names: text");
        Check(merge::StringText(first, "whl_am_c").empty(), "names: no such key");
        Bytes both;
        Check(merge::MergeStringTable(nullptr, second, first, both, error), "names: merged");
        Check(merge::StringText(both, "whl_am_a") == u"First" &&
                  merge::StringText(both, "whl_am_b") == u"B" &&
                  merge::StringText(both, "whl_am_c") == u"C", "names: every mod's text is in it");
    }

    {
        // What the game needs of a built table: a block for each of its 11
        // languages, and entry flags that are not 0, which drops the entry.
        const Bytes built = merge::BuildStringTable({{"whl_am_a", u"A"}, {"whl_am_b", u"B"}});
        const auto at = [&](size_t offset) {
            uint32_t value = 0;
            for (int i = 3; i >= 0; --i)
                value = (value << 8) | (offset + i < built.size() ? built[offset + i] : 0);
            return value;
        };
        const uint32_t languages = at(0);
        bool whole = languages == 11;
        for (uint32_t language = 0; whole && language < languages; ++language) {
            size_t entry = at(4 + 4 * language);
            whole = at(entry) == 2;
            entry += 4;
            for (int i = 0; whole && i < 2; ++i) {
                whole = at(entry) == merge::StringKeyHash(i == 0 ? "whl_am_a" : "whl_am_b") &&
                        entry + 10 <= built.size() && built[entry + 4] == 1;
                const size_t font = at(entry + 6);
                const size_t units = at(entry + 10 + font);
                whole = whole && units == 2;
                entry += 14 + font + 2 * units + 10;
            }
        }
        Check(whole, "names: every language has every entry, none marked as dropped");
    }

    Check(merge::KindOf("UI/mc4stringtable.strtbl") == merge::Kind::kStringTable, "kind strtbl");
    Check(merge::KindOf("tune/vehicle/car_performance_sample_3.lst") == merge::Kind::kSampleList,
          "kind samples");
    Check(merge::KindOf("tune/vehicle/Vehicle0003.lst") == merge::Kind::kVehicleList &&
              merge::KindOf("tune/vehicle/vehicle.lst") == merge::Kind::kVehicleList,
          "kind vehicles");
    Check(merge::KindOf("tune/vehicle/vehicle0009.lst") == merge::Kind::kNone &&
              merge::VehicleListNumber("tune/vehicle/vehicle0009.lst") == 9, "kind unread list");
    Check(merge::KindOf("tune/vehicle/wheel_models0003.list") == merge::Kind::kNone &&
              merge::VehicleListNumber("tune/vehicle/vehicle_x.lst") == -1, "kind other");

    {
        const auto bytes = [](const std::string& text) { return Bytes(text.begin(), text.end()); };
        const auto car = [](const std::string& name, int price) {
            return "Vehicle\r\n{\r\n\tName\t\t" + name + "\r\n\tPrice\t" + std::to_string(price) +
                   "\r\n}\r\n";
        };
        const auto text = [](const Bytes& list) { return std::string(list.begin(), list.end()); };
        const auto has = [&](const Bytes& list, const std::string& part) {
            return text(list).find(part) != std::string::npos;
        };
        std::vector<std::string> names;
        using Names = std::vector<std::string>;
        const std::string maker = "Manufacturer\n{\n\tName\tZender\n}\n";

        Check(!merge::VehicleNames(bytes("Vehicle { Name a }" + std::string(1024 * 1024, ' ')),
                                   names, error), "vehicles: refuse oversized lists");
        Check(!merge::VehicleNames(bytes(std::string("Vehicle { Name a }") + char(0) + car("vp_b", 1)), names, error),
              "vehicles: do not silently truncate a list");
        Check(merge::MergeVehicleList(nullptr, bytes(car("vp_a", 1) + car("vp_a", 2)), {},
                                      out, error) &&
                  merge::VehicleNames(out, names, error) && names == Names{"vp_a"},
              "vehicles: repeats in the lower list");

        const auto vehicle = [](std::string name, std::string maker) {
            return "Vehicle { Name " + name + " Manufacturer " + maker + " }\n";
        };
        merge::VehicleLists base, result;
        base[0] = bytes("Manufacturer { Name first }\n" + vehicle("original", "first"));
        std::vector<merge::VehicleInput> mods{
            {3, bytes(vehicle("same", "first"))},
            {4, bytes("Manufacturer { Name second }\n" + vehicle("same", "first"))},
            {5, bytes(vehicle("later", "second"))},
            {2, bytes(vehicle("early", "second"))},
            {9, bytes(vehicle("late", "unknown"))},
            {0, bytes("Manufacturer { Name first Flag 1 }" + vehicle("original", "unknown"))},
            {6, bytes("opaque")},
            {7, bytes("opaque")},
            {7, bytes(vehicle("ok", "first"))},
            {8, bytes(vehicle("missing", "first"))},
        };
        Check(merge::BuildVehicleLists(base, mods, result,
                                       [](const auto& name) { return name != "missing"; },
                                       false, error), "vehicles: plan all lists");
        Check(has(result[4], "second") && !has(result[4], "same") && has(result[5], "later"),
              "vehicles: a later car needs the maker of a repeated car");
        Check(result[2].empty() && result[8].empty() && has(result[0], "first") &&
                  !has(result[0], "unknown"), "vehicles: maker must already exist");
        Check(has(result[0], "Flag 1"), "vehicles: keep maker edits");
        Check(mods[6].passthrough && !mods[7].passthrough && has(result[7], "ok"),
              "vehicles: preserve a lone unreadable file and ignore a broken shared copy");
        Check(!mods[9].warning.empty(), "vehicles: missing model omitted");

        std::string many;
        for (int i = 0; i < 255; ++i)
            many += "Manufacturer { Name m" + std::to_string(i) + " }\n";
        many += vehicle("excluded", "m254");
        for (int i = 0; i < 1000; ++i) many += vehicle("v" + std::to_string(i), "first");
        mods = {{3, bytes(many)}, {4, bytes(vehicle("extra", "first"))}};
        Check(merge::BuildVehicleLists(base, mods, result, {}, false, error) &&
                  merge::VehicleNames(result[3], names, error) && names.size() == 999 &&
                  !has(result[3], "excluded") && !has(result[3], "m254") && result[4].empty(),
              "vehicles: count the game and all mods against both limits");
        Check(merge::BuildVehicleLists(base, mods, result, {}, true, error) &&
                  merge::VehicleNames(result[3], names, error) && names.size() == 998,
              "vehicles: leave room for restoration");

        // Two mods on one list: both cars, and the maker the second brought is
        // ahead of every vehicle.
        Check(merge::MergeVehicleList(nullptr, bytes(maker + car("vp_b", 2)), bytes(car("vp_a", 1)),
                                      out, error) &&
                  merge::VehicleNames(out, names, error) && names == Names{"vp_b", "vp_a"},
              "vehicles: both mods' cars");
        Check(merge::MergeVehicleList(nullptr, bytes(car("vp_b", 2)), bytes(maker + car("vp_a", 1)),
                                      out, error) &&
                  text(out).starts_with("Manufacturer"), "vehicles: manufacturers go first");

        // The same car in both: the upper one. A shipped car only one changed:
        // that change, whichever side it is on.
        Check(merge::MergeVehicleList(nullptr, bytes(car("VP_A", 2)), bytes(car("vp_a", 1)), out,
                                      error) &&
                  has(out, "Price\t1") && !has(out, "Price\t2"), "vehicles: the first mod's car");
        const Bytes stock = bytes(car("vp_s", 5));
        Check(merge::MergeVehicleList(&stock, bytes(car("vp_s", 9)),
                                      bytes("Vehicle { Name vp_s Price 5 }"), out, error) &&
                  has(out, "Price\t9"), "vehicles: a repeated shipped entry changes nothing");
        Check(merge::MergeVehicleList(&stock, stock, bytes(car("vp_s", 7)), out, error) &&
                  has(out, "Price\t7"), "vehicles: a changed shipped entry stays changed");

        Check(merge::RemoveVehicles(bytes(maker + car("vp_a", 1) + car("Vp_B", 2)), {"vp_b"}, out,
                                    error) &&
                  merge::VehicleNames(out, names, error) && names == Names{"vp_a"} &&
                  has(out, "Zender"), "vehicles: removed one");

        // Cars with no model: out, the rest and the makers stay as they were.
        std::vector<std::string> removed;
        const auto only_a = [](const std::string& name) { return name == "vp_a"; };
        Check(merge::KeepVehicles(bytes(maker + car("VP_C", 3) + car("Vp_A", 1) + car("vp_b", 2)),
                                  only_a, out, removed, error) &&
                  removed == Names{"vp_c", "vp_b"} && merge::VehicleNames(out, names, error) &&
                  names == Names{"vp_a"} && has(out, "Zender") && has(out, "Price\t1"),
              "vehicles: cars with no model are taken out");
        Check(merge::KeepVehicles(bytes(car("vp_a", 1)), only_a, out, removed, error) &&
                  removed.empty() && has(out, "Price\t1"), "vehicles: a car with a model stays");
        Check(merge::KeepVehicles(bytes(car("vp_b", 1)), only_a, out, removed, error) &&
                  removed == Names{"vp_b"} && out.empty(), "vehicles: nothing left of a list");
        Check(merge::KeepVehicles(bytes(maker + car("vp_b", 1)), only_a, out, removed, error) &&
                  has(out, "Zender"), "vehicles: a list of makers alone is kept");
        Check(!merge::KeepVehicles(bytes("sample { name vp_a }"), only_a, out, removed, error),
              "vehicles: a broken list is not touched");

        Check(merge::VehicleNames(bytes("\xEF\xBB\xBF" "Vehicle\n{\nName vp_a\n"), names, error) &&
                  names == Names{"vp_a"}, "vehicles: last block not closed");
        Check(!merge::VehicleNames(bytes("Vehicle { Name a Vehicle { Name b }"), names, error) &&
                  !merge::VehicleNames(bytes("Vehicle { Price 1 }"), names, error) &&
                  !merge::VehicleNames(bytes("sample { name a }"), names, error),
              "vehicles: a broken list is refused");
    }

    {
        using Names = std::vector<std::string>;
        const auto bytes = [](const std::string& s) { return Bytes(s.begin(), s.end()); };
        const auto text = [](const Bytes& list) { return std::string(list.begin(), list.end()); };
        const std::string maker = "Manufacturer\n{\n\tName\tZender\n\tCanBeOnFire\t1\n}\n";
        const auto car = [](const std::string& body) { return "Vehicle\n{\n" + body + "}\n"; };
        const std::string head = "Name vp_a\nPoliceDesc vp_a\nClass TUNER\nManufacturer Zender\n";
        const std::string fits = maker + car(head + "Unknown 3\n") + car("NOTFORSALE\n" + head);
        Bytes out;
        Names left;
        std::string error;
        Check(merge::LeaveOutMisfits(bytes(fits), out, left, error) && left.empty() && out == bytes(fits),
              "misfits: a whole block, unknown lines and a flag are left alone");
        Check(merge::LeaveOutMisfits(bytes(maker + car("Name vp_b\nManufacturer Zender\n") +
                                           car("Name vp_c\nClass TUNER\nManufacturer Zender\n") +
                                           car("PoliceDesc x\nName vp_d\nClass c\nManufacturer Zender\n") +
                                           car(head) + "Manufacturer\n{\n\tCanBeOnFire 1\n\tName Other\n}\n"),
                                     out, left, error) &&
                  left == Names{"vp_b", "vp_c", "vp_d", "other"} &&
                  text(out).find("vp_a") != std::string::npos && text(out).find("vp_b") == std::string::npos,
              "misfits: a car without a field the game reads is left out, and a maker without its name first");

        // The game's reader needs a closing brace outside any comment.
        const auto closed = [&](const std::string& list) {
            Names names;
            if (!merge::LeaveOutMisfits(bytes(list + "Vehicle\n{\nName vp_z\n}"), out, left, error)) return false;
            return left == Names{"vp_z"} && text(out).find("\n}") != std::string::npos;
        };
        Check(closed(maker + car(head + "; old price } 100\n")), "misfits: a brace in a comment is no brace");
        Bytes merged;
        Check(merge::MergeVehicleList(nullptr, bytes(maker), bytes("Vehicle\n{\n" + head + "; the end"), merged,
                                      error) &&
                  text(merged).find("; the end\r\n}") != std::string::npos,
              "misfits: the brace a file lacks is added after the comment, not in it");
        Names names;
        Check(merge::VehicleNames(bytes("; cars {\n" + car(head) + "; done }\n"), names, error) &&
                  names == Names{"vp_a"},
              "misfits: comments between blocks are passed over");
    }

    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}

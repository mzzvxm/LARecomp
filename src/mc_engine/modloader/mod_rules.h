// Small rules of the modloader that can be checked without the game.
// Standard library only, so that mod_rules_test.cpp builds on its own.
#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mc::modloader::rules {

inline std::string Lower(std::string text) {
    for (char& c : text)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return text;
}

// Whether a wheel's file name can stand in the wheel catalog. A wheel list is
// split on blanks and braces, and a name in it is at most 31 characters.
inline bool CatalogName(std::string_view name) {
    return !name.empty() && name.size() <= 31 &&
           std::all_of(name.begin(), name.end(), [](char c) {
               return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                      c == '_' || c == '-';
           });
}

// Whether an archive path is one of the game's wheel lists, of any number.
inline bool IsWheelList(std::string_view path) {
    const std::string lower = Lower(std::string(path));
    return lower.starts_with("tune/vehicle/wheel_models") && lower.ends_with(".list");
}

// Whether to say that a wheel file got no place in the catalog by its file name.
// Not when its mod's own wheel list names it: it is in the catalog through the
// list, and renaming the file would take it out.
inline bool ReportUnlisted(std::string_view name, const std::vector<std::string>& listed) {
    const std::string wanted = Lower(std::string(name));
    return std::none_of(listed.begin(), listed.end(),
                        [&](const std::string& other) { return Lower(other) == wanted; });
}

// The wheel whose model a mod's wheel is given when its own could not be built,
// or "" when it needs none: the game ships one under its name, or one was built.
// A wheel in the catalog with no model leaves a car wearing it with no wheels.
// `stock(name)` says whether the game's own archive has a wheel of that name,
// `dlc(name)` whether an installed content package does. Only a wheel in the
// game's archive can be copied, so a content package's donor gives way to the
// placeholder.
template <class Stock, class Dlc>
std::string StandInModel(std::string_view asset, std::string_view donor,
                         std::string_view placeholder, bool built, Stock stock, Dlc dlc) {
    if (built || stock(std::string(asset)) || dlc(std::string(asset))) return {};
    if (!donor.empty() && stock(std::string(donor))) return std::string(donor);
    return std::string(placeholder);
}

// The name of a car's own wheel, as the game makes it (sub_8238F9D0).
inline std::string StockRimName(std::string_view car) {
    if (car.find("DUB") != std::string_view::npos) return "whl_am_tis_tis07";
    if (car.find("vpd_") != std::string_view::npos)
        return "whld_stk_" + std::string(car.substr(std::min<size_t>(4, car.size())));
    return "whl_stk_" + std::string(car.substr(std::min<size_t>(3, car.size())));
}

// The wheel a car gets when the one it was saved with is past the end of the
// catalog, which is where a removed mod's wheel is left: the car's own, or the
// catalog's first, one of the game's. The game asks for the model without
// checking the number. `name_at(i)` is the catalog's i-th name, and an index
// inside the catalog stays as it is.
template <class NameAt>
uint32_t RimInCatalog(uint32_t index, uint32_t count, std::string_view car, NameAt name_at) {
    if (index < count || count == 0) return index;
    const std::string own = StockRimName(car);
    for (uint32_t i = 0; i < count; ++i) {
        const std::string_view name = name_at(i);
        if (std::equal(name.begin(), name.end(), own.begin(), own.end(), [](char a, char b) {
                return std::tolower(static_cast<unsigned char>(a)) ==
                       std::tolower(static_cast<unsigned char>(b));
            }))
            return i;
    }
    return 0;
}

// The tire brand a car model is given when the one asked for is past the end of
// the catalog, as happens when the wheel lists name fewer brands than the
// garage's menus or a saved car do. The game looks the brand up without
// checking the number. `worn` is the brand the model already shows; without one
// it gets the catalog's first. A brand inside the catalog stays as it is.
inline uint32_t BrandInCatalog(uint32_t brand, uint32_t count, uint32_t worn) {
    if (brand < count || count == 0) return brand;
    return worn < count ? worn : 0;
}

// The order of names that mods and their files are read in, the same on every
// system: the one Windows lists a folder in, which ignores the case of ASCII
// letters, with a path's folders compared one at a time. Names that differ only
// in case, which only Linux allows side by side, go by their bytes.
inline bool NameLess(std::string_view a, std::string_view b) {
    const auto fold = [](char c) -> unsigned {
        if (c == '/' || c == '\\') return 1;
        if (c >= 'a' && c <= 'z') return static_cast<unsigned>(c - 'a' + 'A');
        return static_cast<unsigned char>(c);
    };
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i)
        if (fold(a[i]) != fold(b[i])) return fold(a[i]) < fold(b[i]);
    return a.size() != b.size() ? a.size() < b.size() : a < b;
}

// Sorts what a mod scan found by mod, then by the name `key` gives each entry.
template <class Entry, class Key>
void SortByName(std::vector<Entry>& entries, Key key) {
    std::stable_sort(entries.begin(), entries.end(), [&](const Entry& a, const Entry& b) {
        if (a.mod_name != b.mod_name) return NameLess(a.mod_name, b.mod_name);
        return NameLess(key(a), key(b));
    });
}

// rim_order.txt: the catalog's names, one per line, and in comment lines, which
// older builds skip, the mod that each added wheel's name belongs to.
using RimOwners = std::map<std::string, std::string>;  // lowercased name, mod
constexpr std::string_view kRimOwnerLine = "# owner ";

inline RimOwners ParseRimOwners(std::string_view text) {
    RimOwners owners;
    while (!text.empty()) {
        const size_t end = text.find('\n');
        std::string_view line = text.substr(0, end);
        text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (!line.starts_with(kRimOwnerLine)) continue;
        line.remove_prefix(kRimOwnerLine.size());
        const size_t tab = line.find('\t');
        if (tab == 0 || tab == std::string_view::npos || tab + 1 == line.size()) continue;
        owners.emplace(Lower(std::string(line.substr(0, tab))), std::string(line.substr(tab + 1)));
    }
    return owners;
}

inline std::string FormatRimOrder(const std::vector<std::string>& names, const RimOwners& owners) {
    std::string text =
        "# The rim catalog's order, which saved cars depend on. New rims are added at the\n"
        "# end; a removed one keeps its place. Deleting this file renumbers the rims and\n"
        "# saved cars may change wheels.\n";
    for (const auto& [name, mod] : owners)
        if (mod.find('\n') == std::string::npos)
            text.append(kRimOwnerLine).append(name).append("\t").append(mod).append("\n");
    for (const std::string& name : names) text.append(name).append("\n");
    return text;
}

// The owners to keep in rim_order.txt: this run's, and those the file holds for
// names no installed wheel has.
inline RimOwners KeptRimOwners(RimOwners now, const RimOwners& held) {
    now.insert(held.begin(), held.end());
    return now;
}

// Two mods can add a wheel of the same name, and one of them would then never be
// seen: the archive holds one file per path and the catalog one place per name.
// One keeps the name: the mod `owners` records for it when that mod is
// installed, else the first in `rims`, which the name then belongs to: a folder
// that was renamed or updated must not lose it to a later mod. The others go in under `own_of(rim)`,
// made from their mod's name so that it is the same on every run, and a name
// `remembered` holds is used again even when the other mod is gone, since saved
// cars store the place. A copy of the same wheel (`same`) is dropped. Entries
// that `adds` refuses keep their names. New names are recorded in `owners`.
// Returns, per mod, the names that changed.
enum class Repeated { kSameWheel, kNoFreeName, kRenamed };

template <class Entry, class Adds, class OwnName, class Same, class Note>
std::map<std::string, std::map<std::string, std::string>> SeparateRepeated(
    std::vector<Entry>& rims, const std::vector<std::string>& remembered, RimOwners& owners,
    Adds adds, OwnName own_of, Same same, Note note) {
    const auto owns = [&](const Entry& rim) {
        const auto owner = owners.find(Lower(rim.asset));
        return owner != owners.end() && owner->second == rim.mod_name && adds(rim);
    };
    std::stable_partition(rims.begin(), rims.end(), owns);
    std::set<std::pair<std::string, std::string>> installed;  // name, mod
    for (const Entry& rim : rims) installed.emplace(Lower(rim.asset), rim.mod_name);

    std::map<std::string, std::map<std::string, std::string>> renames;
    std::map<std::string, size_t> taken;  // name, and which entry of `kept` has it
    std::vector<Entry> kept;
    for (Entry& rim : rims) {
        const std::string name = Lower(rim.asset);
        if (!adds(rim)) {
            kept.push_back(std::move(rim));
            continue;
        }
        const std::string own = own_of(rim);
        const bool known = !owns(rim) && std::find(remembered.begin(), remembered.end(), own) !=
                                             remembered.end();
        const auto other = taken.find(name);
        if (other == taken.end() && !known) {
            taken.emplace(name, kept.size());
            kept.push_back(std::move(rim));
            continue;
        }
        if (other != taken.end() && !known) {
            const Entry& first = kept[other->second];
            if (first.mod_name == rim.mod_name) {
                kept.push_back(std::move(rim));
                continue;
            }
            if (same(first, rim)) {
                note(Repeated::kSameWheel, rim, first.mod_name, own);
                continue;
            }
        }
        if (taken.contains(Lower(own))) {
            note(Repeated::kNoFreeName, rim, std::string(), own);
            continue;
        }
        note(Repeated::kRenamed, rim, std::string(), own);
        renames[rim.mod_name][rim.asset] = own;
        rim.file_name = rim.asset;
        rim.asset = own;
        taken.emplace(Lower(own), kept.size());
        kept.push_back(std::move(rim));
    }
    rims = std::move(kept);
    for (const Entry& rim : rims) {
        if (!adds(rim)) continue;
        const std::string name = Lower(rim.asset);
        const auto [owner, added] = owners.emplace(name, rim.mod_name);
        if (!added && !installed.contains({name, owner->second})) owner->second = rim.mod_name;
    }
    return renames;
}

// Whether a new car's folder leaves out its donor's tune. The game ships the
// GT-R's as a placeholder that must not stand where the restored car looks for
// it, and that is only so for the GT-R itself: another car built on it gets the
// copy under its own name, which `tune = rename` rewrites.
inline bool SkipsGtrPlaceholder(std::string_view file, std::string_view car, std::string_view donor,
                                bool restored) {
    return restored && donor == "vp_nsn_gtr_08" &&
           Lower(std::string(car)) == donor && file == std::string(donor) + ".xct";
}

// A brand's logo is padded out to the shape of the movie's, so a picture longer
// than this on a side would ask for more memory than there is.
constexpr unsigned kLogoSide = 4096;
inline bool LogoFits(unsigned width, unsigned height) {
    return width <= kLogoSide && height <= kLogoSide;
}

// Whether a part can be remembered as bought: it has a purchase bit only below
// the number its category holds, and past that the bits are the next one's.
inline bool HasPurchaseBit(int variant, int bits) { return variant < bits; }

// Writes `pieces` parts of one thing, all or none: `place` writes part `i` into a
// copy of `state`, which replaces `state` only when every part has gone in.
template <class State, class Place>
bool AllOrNothing(State& state, size_t pieces, Place place) {
    State trial = state;
    for (size_t i = 0; i < pieces; ++i)
        if (!place(trial, i)) return false;
    state = std::move(trial);
    return true;
}

}  // namespace mc::modloader::rules

#pragma once
// Which mod the bytes at an offset of the mod archive came from. The archive keeps no names, so this goes by the entry that holds the
// offset and by what the writer noted about each entry it was given (Rpf3Writer::Sources).

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "rpf3.h"

namespace mc::modloader {

// The mods' folder names; empty when the entry at `offset` is not one a mod supplied.
inline std::vector<std::string> ModsAtOffset(const Rpf3Reader& archive, const std::vector<Rpf3Source>& sources, uint64_t offset) {
    std::vector<std::string> mods;
    Rpf3Entry root;
    if (!archive.Root(root)) return mods;
    std::vector<Rpf3Entry> open{root}, children;
    // Every entry at the offset counts: entries with the same bytes share one place.
    while (!open.empty()) {
        const Rpf3Entry directory = open.back();
        open.pop_back();
        if (!archive.Children(directory, children)) continue;
        for (const Rpf3Entry& entry : children) {
            if (entry.is_directory()) {
                open.push_back(entry);
                continue;
            }
            if (offset < entry.data_offset() || offset >= entry.data_offset() + entry.size) continue;
            for (const Rpf3Source& source : sources) {
                if (source.hash != entry.hash || source.size != entry.size) continue;
                for (const std::string& origin : source.origins) {
                    if (origin.rfind("mod:", 0) != 0) continue;
                    const std::string name = origin.substr(4);
                    if (std::find(mods.begin(), mods.end(), name) == mods.end()) mods.push_back(name);
                }
            }
        }
    }
    return mods;
}

}  // namespace mc::modloader

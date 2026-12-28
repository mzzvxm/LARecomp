#include "gtr_lists.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <sstream>

namespace mc::modloader::gtr {
namespace {

std::string Lower(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

}  // namespace

bool IsReadSampleList(std::string_view path) {
    const std::string lower = Lower(path);
    for (int i = 0; i < kSampleListCount; ++i) {
        char name[64];
        std::snprintf(name, sizeof(name), "tune/vehicle/car_performance_sample_%d.lst", i);
        if (lower == name) return true;
    }
    return false;
}

bool AppendEntry(Bytes& text, std::string_view car, std::string_view block) {
    if (Lower(std::string_view(reinterpret_cast<const char*>(text.data()), text.size()))
            .find(Lower(car)) != std::string::npos)
        return false;
    while (!text.empty() && text.back() == 0) text.pop_back();
    if (!text.empty() && text.back() != '\n') text.insert(text.end(), {'\r', '\n'});
    text.insert(text.end(), block.begin(), block.end());
    return true;
}

bool ListsVehicle(const Bytes& text, std::string_view car) {
    std::istringstream words(Lower(std::string_view(reinterpret_cast<const char*>(text.data()),
                                                    text.size())));
    const std::string wanted = Lower(car);
    for (std::string word, before; words >> word; before = word)
        if (before == "name" && word == wanted) return true;
    return false;
}

bool AddToLists(const ReadList& current, std::string_view car, std::string_view roster_block,
                std::string_view sample_block, std::vector<ListFile>& out, std::string& failed) {
    const struct {
        const char* path;
        std::string_view block;
    } lists[] = {{kRosterPath, roster_block}, {kSamplesPath, sample_block}};
    for (const auto& list : lists) {
        Bytes text;
        if (!current(list.path, text)) {
            failed = list.path;
            return false;
        }
        if (list.path == kRosterPath) {
            bool listed = false;
            for (int i = 1; i <= kExtraRosterCount && !listed; ++i) {
                char name[64];
                std::snprintf(name, sizeof(name), "tune/vehicle/vehicle%04d.lst", i);
                Bytes extra;
                listed = current(name, extra) && ListsVehicle(extra, car);
            }
            if (listed) continue;
        }
        if (AppendEntry(text, car, list.block)) out.push_back(ListFile{list.path, std::move(text)});
    }
    return true;
}

}  // namespace mc::modloader::gtr

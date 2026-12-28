// The archives of the installed downloadable content, read on the host so the
// mod archive can be built on top of them.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "rpf3.h"

namespace rex::xam {
class IContentManager;
}

namespace mc::modloader {

class DlcContent {
 public:
    struct Version {
        std::string package;
        std::vector<uint8_t> data;
    };

    // `content_dir` holds one folder per installed package
    // (<user root>/0000000000000000/545407F8/00000002). Packages are taken in
    // name order, the order the game is handed them and so mounts them in.
    void Open(const std::filesystem::path& content_dir);

    bool empty() const { return archives_.empty(); }

    // The plain file at `path` in every package that has it, in mount order.
    // Resources are left out: nothing merges them.
    std::vector<Version> Versions(std::string_view path) const;

    // The resource at `path`, packed as the archive holds it, of the first package that has it.
    bool ReadResource(std::string_view path, std::vector<uint8_t>& out) const;

    // Whether any package has a file, resource or not, at `path`.
    bool Has(std::string_view path) const;

 private:
    struct Archive {
        std::string package;
        Rpf3Reader reader;
    };
    std::vector<std::unique_ptr<Archive>> archives_;
};

// Keeps the content folders the game cannot load away from it (dlc_packages.h) and names each in the log. Before the
// game starts, with the title loaded.
void HideUnplayableContent(rex::xam::IContentManager& content, const std::filesystem::path& user_root);

// The content of this install, opened on first use.
const DlcContent& InstalledDlc();

}  // namespace mc::modloader

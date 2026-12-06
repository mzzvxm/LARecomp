#include "dlc_content.h"

#include <algorithm>
#include <cctype>

#include <rex/path_settings.h>

#include "../../larecomp_log.h"
#include "settings/immortal.h"

namespace mc::modloader {

void DlcContent::Open(const std::filesystem::path& content_dir) {
    std::error_code ec;
    std::vector<std::filesystem::path> packages;
    for (const auto& child : std::filesystem::directory_iterator(content_dir, ec))
        if (child.is_directory(ec)) packages.push_back(child.path());

    const auto folded = [](const std::filesystem::path& path) {
        std::u8string name = path.filename().u8string();
        std::transform(name.begin(), name.end(), name.begin(), [](char8_t c) {
            return static_cast<char8_t>(std::toupper(static_cast<unsigned char>(c)));
        });
        return name;
    };
    std::sort(packages.begin(), packages.end(),
              [&](const auto& a, const auto& b) { return folded(a) < folded(b); });

    for (const std::filesystem::path& package : packages) {
        // The suffix is the region letter the game builds the name with; 'a' is
        // every region but Japan.
        const std::filesystem::path file = package / "xarchive_dlc_a.rpf";
        if (!std::filesystem::exists(file, ec)) continue;
        const std::u8string utf8 = package.filename().u8string();
        auto archive = std::make_unique<Archive>();
        archive->package.assign(utf8.begin(), utf8.end());
        if (!archive->reader.Open(file)) {
            LARECOMP_APP_WARN("[mods] content '{}': cannot read its archive, its files are not "
                              "merged with the mods", archive->package);
            continue;
        }
        archives_.push_back(std::move(archive));
    }
}

std::vector<DlcContent::Version> DlcContent::Versions(std::string_view path) const {
    std::vector<Version> out;
    for (const auto& archive : archives_) {
        Rpf3Entry entry;
        if (!archive->reader.Find(path, entry) || entry.is_directory() || entry.is_resource())
            continue;
        Version version{archive->package, {}};
        if (!archive->reader.ReadPlainFile(entry, version.data)) {
            LARECOMP_APP_WARN("[mods] content '{}': cannot read {}", archive->package, path);
            continue;
        }
        out.push_back(std::move(version));
    }
    return out;
}

bool DlcContent::Has(std::string_view path) const {
    for (const auto& archive : archives_) {
        Rpf3Entry entry;
        if (archive->reader.Find(path, entry) && !entry.is_directory()) return true;
    }
    return false;
}

const DlcContent& InstalledDlc() {
    static DlcContent& content = *[] {
        auto* opened = &larecomp::Leak<DlcContent>();
        const std::filesystem::path user_root = rex::GetPathSettings().user_root.Get();
        opened->Open(user_root / "0000000000000000" / "545407F8" / "00000002");
        return opened;
    }();
    return content;
}

}  // namespace mc::modloader

#pragma once

#include "mod_download_publish_rules.h"

#include <cstdint>
#include <filesystem>
#include <limits>
#include <system_error>
#include <utility>
#include <vector>

namespace mc::modloader {

enum class LocalScanState { kComplete, kPartial, kInaccessible };

struct LocalDirectoryErrors {
    std::error_code open;
    std::error_code advance;
};

template <class Iterator, class Visit>
LocalDirectoryErrors VisitLocalEntries(const std::filesystem::path& dir, const Visit& visit) {
    LocalDirectoryErrors errors;
    Iterator it(dir, errors.open);
    if (errors.open) return errors;
    const Iterator end{};
    for (; !errors.advance && it != end; it.increment(errors.advance)) {
        visit(*it);
    }
    return errors;
}

// The visitor returns false when any part of a mod could not be read.
template <class Iterator = std::filesystem::directory_iterator, class Visit>
LocalScanState VisitLocalModDirectories(const std::filesystem::path& root, const Visit& visit) {
    namespace fs = std::filesystem;
    bool partial = false;
    const auto errors = VisitLocalEntries<Iterator>(root, [&](const auto& entry) {
        std::error_code ec;
        const auto status = entry.status(ec);
        if (ec || !fs::exists(status)) {
            partial = true;
        } else if (fs::is_directory(status)) {
            partial |= !visit(entry.path());
        }
    });
    if (errors.open == std::errc::no_such_file_or_directory) return LocalScanState::kComplete;
    if (errors.open) return LocalScanState::kInaccessible;
    return partial || errors.advance ? LocalScanState::kPartial : LocalScanState::kComplete;
}

template <class Visit>
LocalScanState VisitInstalledModDirectories(const std::filesystem::path& root, const Visit& visit, bool& restored) {
    restored = larecomp::browser::download::RestorePendingMods(root);
    return VisitLocalModDirectories(root, visit);
}

struct LocalModTotals {
    std::uint64_t bytes = 0;
    std::uint64_t files = 0;
    bool partial = false;
    bool missing = false;
};

struct LocalFileSize {
    std::uintmax_t operator()(const std::filesystem::directory_entry& entry, std::error_code& ec) const {
        // Query the path directly because the entry may cache a file that has disappeared.
        return std::filesystem::file_size(entry.path(), ec);
    }
};

template <class Iterator = std::filesystem::directory_iterator, class FileSize = LocalFileSize>
LocalModTotals ReadLocalModTotals(const std::filesystem::path& mod_dir, const FileSize& file_size = {}) {
    namespace fs = std::filesystem;
    LocalModTotals totals;
    std::vector<fs::path> pending;
    const auto visit = [&](const auto& entry) {
        std::error_code ec;
        auto status = entry.symlink_status(ec);
        if (!ec && fs::is_directory(status)) {
            pending.push_back(entry.path());
            return;
        }
        // Like the default recursive iterator, count file links and leave directory links alone.
        if (!ec && fs::is_symlink(status)) status = entry.status(ec);
        if (ec || !fs::exists(status)) {
            totals.partial = true;
            return;
        }
        if (!fs::is_regular_file(status)) return;
        const auto size = file_size(entry, ec);
        if (ec || size > (std::numeric_limits<std::uint64_t>::max)() - totals.bytes) {
            totals.partial = true;
            return;
        }
        totals.bytes += size;
        ++totals.files;
    };

    const auto errors = VisitLocalEntries<Iterator>(mod_dir, visit);
    if (errors.open == std::errc::no_such_file_or_directory || errors.open == std::errc::not_a_directory) {
        totals.missing = true;
        return totals;
    }
    totals.partial |= errors.open || errors.advance;

    // Open subdirectories independently so an unreadable subtree leaves its siblings available.
    while (!pending.empty()) {
        auto dir = std::move(pending.back());
        pending.pop_back();
        const auto subtree = VisitLocalEntries<Iterator>(dir, visit);
        totals.partial |= subtree.open || subtree.advance;
    }
    return totals;
}

}  // namespace mc::modloader

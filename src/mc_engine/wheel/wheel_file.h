#pragma once
//
// Writing wheel_profiles.ini so that a full disk or a read-only file cannot lose what was in it: the new text goes
// to a file beside it, is read back, and only then takes its place. Standard library only.
//

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

namespace larecomp::wheel::file {

// The file's text. A file that is not there is empty; false only when it is there and cannot be read.
inline bool Read(const std::filesystem::path& path, std::string& text) {
    text.clear();
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return !ec;
    if (std::filesystem::is_directory(path, ec)) return false;
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return !in.bad();
}

// Puts `text` at `path`. False, with the file as it was, when that cannot be done. `written` is for the test: it
// runs between the write and the read back, to stand in for a disk that kept something else.
inline bool Put(const std::filesystem::path& path, const std::string& text,
                void (*written)(const std::filesystem::path&) = nullptr) {
    std::filesystem::path next = path;
    next += ".tmp";
    {
        std::ofstream out(next, std::ios::binary | std::ios::trunc);
        out << text;
        out.close();
        if (!out) return false;
    }
    if (written) written(next);
    std::string back;
    std::error_code ec;
    if (Read(next, back) && back == text) {
        std::filesystem::rename(next, path, ec);
        if (!ec) return true;
    }
    std::filesystem::remove(next, ec);
    return false;
}

// Puts the new text in place of `old_text`, which Read gave, and keeps that in <path>.bak.
inline bool Replace(const std::filesystem::path& path, const std::string& old_text, const std::string& text) {
    std::filesystem::path bak = path;
    bak += ".bak";
    if (!old_text.empty()) Put(bak, old_text);
    return Put(path, text);
}

}  // namespace larecomp::wheel::file

#pragma once
//
// A server's mods (browser_protocol.h, ModManifest): which ones this game is
// missing or has in another version, downloading them from the relay's HTTP
// service into models/. Everything here blocks; call it from worker threads.
//

#include "mod_download_pool.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace larecomp::browser {

enum class ModState { kInstalled, kMissing, kOutdated };

struct ModFile {
    std::string path;  // relative, '/'-separated
    uint64_t bytes = 0;
    uint64_t hash = 0;  // FNV-1a 64
    bool have = false;  // the local copy matches
};

// What a mod says about itself: mod.toml at the root of its folder (the mod
// loader only reads meshes there, so it never sees it):
//   title = "Nissan Silvia S15"
//   description = "..."
//   author = "..."
//   version = "1.2.0"
//   image = "preview.png"   (PNG or JPG in the same folder, 1 MB at most)
struct ModInfo {
    std::string title;
    std::string description;
    std::string author;
    std::string version;
    std::string image;  // file name inside the mod
};

ModInfo ParseModInfo(const std::string& text);
// mod.toml (and its image) in the given mod folder, empty when absent.
ModInfo ReadLocalModInfo(const std::filesystem::path& mod_dir);
std::vector<uint8_t> ReadLocalModImage(const std::filesystem::path& mod_dir, const ModInfo& info);
// Dotted numbers compared piece by piece ("1.10" > "1.9"); <0 when a is older.
// Anything that is not a number compares as text.
int CompareVersions(const std::string& a, const std::string& b);

struct ServerMod {
    std::string name;
    bool required = false;
    uint64_t bytes = 0;       // all its files
    uint64_t need_bytes = 0;  // what is not here yet
    ModState state = ModState::kMissing;
    std::vector<ModFile> files;
    ModInfo info;                // the server's mod.toml, when asked for
    std::vector<uint8_t> image;  // its image, when asked for
};

struct ModCheck {
    bool ok = false;     // the manifest was read
    std::string error;   // why not
    std::vector<ServerMod> mods;
    bool RequiredReady() const;  // every required mod is installed as the server has it
    bool AllReady() const;
};

// Reads the server's manifest and compares it with models/ here. Hashes only
// the local files whose size already matches.
// with_info also reads each mod's mod.toml; with_images also its image.
// An empty models_dir resolves the local mod root on demand. The list and each
// mod.toml are asked again for a short while when the connection fails; `cancel`
// ends that at once.
ModCheck CheckServerMods(const std::string& host, uint16_t http_port, bool with_info = false,
                         bool with_images = false, const std::filesystem::path& models_dir = {},
                         const std::atomic<bool>* cancel = nullptr, const download::FetchWait& wait = {});

// One of the server's mod files, held in memory.
struct ServerFile {
    std::string mod;
    ModFile file;
    std::string data;
};

// Reads the files of the server's mods that `wanted` picks, straight from the server: nothing of it touches the disk or is
// taken from there. A file already in `files` that the server still lists the same way is kept. False, with `files` as they
// were, when any of it could not be read. `wanted` has to look at the size: the files stay in memory.
bool FetchServerFiles(const std::string& host, uint16_t http_port,
                      const std::function<bool(const std::string& mod, const ModFile& file)>& wanted,
                      std::vector<ServerFile>& files, std::string& error, const std::atomic<bool>* cancel = nullptr,
                      const download::FetchWait& wait = {});

// A download of some of a check's mods. Each attempt stages its files in a private
// folder, and one that fails leaves the complete ones for the next. After verification, the old version moves to a backup and the new one
// takes its name. A refused update restores the backup or leaves it for retry.
class ModDownload {
public:
    struct Progress {
        uint64_t done = 0;
        uint64_t total = 0;
        std::string current;  // "mod/path"
        bool waiting = false;  // the server is busy with other downloads
        bool retrying = false;  // the connection was lost and is being tried again
        bool finished = false;
        bool failed = false;
        std::string error;
    };

    // An empty models_dir resolves the local mod root on demand.
    // `wait` is how long a busy server or a failing connection is put up with.
    ModDownload(std::string host, uint16_t http_port, std::vector<ServerMod> mods,
                std::filesystem::path models_dir = {}, const download::FetchWait& wait = {});
    ~ModDownload();
    void Cancel();
    Progress Get() const;

    struct State;  // the download thread's, defined in mod_download.cpp

private:
    std::shared_ptr<State> state_;
};

std::string FormatBytes(uint64_t bytes);

}  // namespace larecomp::browser

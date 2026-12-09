#pragma once

#include <algorithm>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <utility>

#include "../scene.h"
#include "director.h"
#include "scene_publication.h"

namespace mc::cinematic::director {

inline constexpr size_t kSceneNameMax = 64;
inline constexpr double kNewSceneEnd = 12.0;

inline bool ValidNewSceneName(std::string_view name) {
    if (name.empty() || name.size() > kSceneNameMax) return false;
    if (!std::ranges::all_of(name, [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '-' || c == '_';
        })) return false;
    if (name.size() > 4) return true;
    std::string upper(name);
    for (char& c : upper) if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    // Windows also reserves these device names with a file extension.
    if (upper == "CON" || upper == "PRN" || upper == "AUX" || upper == "NUL") return false;
    return !(upper.size() == 4 && (upper.starts_with("COM") || upper.starts_with("LPT")) &&
             upper.back() >= '0' && upper.back() <= '9');
}

inline bool SceneEntryExists(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::exists(std::filesystem::symlink_status(path, ec));
}

inline bool SceneNameTaken(const std::filesystem::path& working_folder, std::string_view name) {
    return !working_folder.empty() && ValidNewSceneName(name) &&
           SceneEntryExists(working_folder / "scenes" / (std::string(name) + ".scene"));
}

inline std::string SuggestSceneName(const std::filesystem::path& working_folder) {
    for (size_t n = 1;; ++n) {
        const std::string name = "scene-" + std::to_string(n);
        if (!SceneNameTaken(working_folder, name)) return name;
    }
}

inline bool SceneFolderWithin(const std::filesystem::path& folder, const std::filesystem::path& root) {
    if (root.empty()) return false;
    std::error_code ec;
    const auto parent = std::filesystem::weakly_canonical(root, ec);
    const auto relative = folder.lexically_relative(parent);
    return !ec && !relative.empty() && *relative.begin() != "..";
}

using LoadNewScene = std::function<void(const std::filesystem::path&, const Responder&)>;

inline void HandleSceneNew(const Request& req, const Responder& r, const std::filesystem::path& working_folder,
                           const std::filesystem::path& write_root, const LoadNewScene& load) {
    const std::string name = req.args.StringOr("name", "");
    if (!ValidNewSceneName(name)) {
        return r.Fail(ErrorCode::kBadArgs, "scene.new: 'name' must be 1-64 ASCII letters, digits, hyphens or underscores, excluding device names");
    }
    const double end = req.args.NumberOr("end", 0.0);
    if (!(end > 0.0 && end <= kMaxSceneSeconds)) {
        return r.Fail(ErrorCode::kBadArgs, "scene.new: 'end' must be greater than 0 and at most 86400 seconds");
    }
    if (working_folder.empty()) return r.Fail(ErrorCode::kFailed, "scene.new: cannot find the working folder");
    std::error_code ec;
    const auto folder = std::filesystem::weakly_canonical(working_folder / "scenes", ec);
    if (ec || !SceneFolderWithin(folder, working_folder)) {
        return r.Fail(ErrorCode::kRefused, "scene.new: the scenes folder must resolve inside the working folder");
    }
    if (!SceneFolderWithin(folder, write_root)) {
        return r.Fail(ErrorCode::kRefused, "scene.new: set mcla_director_root to include the working folder's scenes directory");
    }
    std::filesystem::create_directories(folder, ec);
    if (ec) return r.Fail(ErrorCode::kFailed, "scene.new: cannot create the scenes folder: " + ec.message());

    char seconds[32];
    const auto number = std::to_chars(seconds, seconds + sizeof(seconds), end);
    const std::string text = "scene " + name + " fps 60 step 1/60\nend " + std::string(seconds, number.ptr) + "\n";
    const auto path = folder / (name + ".scene");
    std::string error;
    if (!scene_publication::WriteExclusive(path, text, &error)) {
        if (!SceneEntryExists(path)) return r.Fail(ErrorCode::kFailed, error);
        Json details = Json::Object();
        details.Set("name_taken", true);
        return r.Fail(ErrorCode::kRefused, "scene.new: the name '" + name + "' is taken", std::move(details));
    }
    load(path, r);
}

inline Schema SceneNewSchema() {
    return {"scene", "create a scene in the working folder's scenes folder and start it after the free camera takes over",
            {{"name", ArgType::kString, true, "1-64 ASCII letters, digits, hyphens or underscores, without .scene"},
             {"end", ArgType::kNumber, true, "end time in seconds (greater than 0, at most 86400)"}},
            "{path, state}", true};
}

class NewSceneCamera {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr auto kWait = std::chrono::seconds(10);

    void Arm(std::string path) {
        *this = {};
        path_ = std::move(path);
    }
    bool HasRequest() const { return !path_.empty(); }
    bool Pending() const { return HasRequest() && !fallback_; }
    bool OnLoaded(std::string_view path, bool ok, Clock::time_point now = Clock::now()) {
        if (!Pending() || path != path_ || loaded_) return false;
        if (!ok) {
            *this = {};
            return false;
        }
        loaded_ = true;
        deadline_ = now + kWait;
        return true;
    }
    void NoteCamera(bool freecam) {
        if (loaded_) freecam_visible_ = freecam;
    }
    bool CanStart(std::string_view path) const {
        return !Pending() || path != path_ || (loaded_ && freecam_visible_);
    }
    bool UseSelectedCamera() {
        return Release("Free camera handover cancelled. Using the selected camera.");
    }
    bool Tick(Clock::time_point now, const auto& disable_free_camera) {
        if (!loaded_ || freecam_visible_ || now < deadline_ ||
            !Release("Free camera handover timed out. Using the current camera.")) return false;
        disable_free_camera();
        return true;
    }
    std::string_view Notice() const {
        if (fallback_) return fallback_;
        if (Pending() && loaded_ && !freecam_visible_) return "Waiting for the free camera to take over.";
        return {};
    }
    void OnStarted(std::string_view path) {
        if (path == path_ && Pending()) *this = {};
    }
    void KeepFor(std::string_view path) {
        if (path != path_) *this = {};
    }

private:
    bool Release(const char* notice) {
        if (!Pending()) return false;
        fallback_ = notice;
        return true;
    }

    std::string path_;
    bool loaded_ = false;
    bool freecam_visible_ = false;
    Clock::time_point deadline_{};
    const char* fallback_ = nullptr;
};

}  // namespace mc::cinematic::director

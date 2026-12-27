#include "decals_ui.h"

#ifndef REXGLUE_HAS_XEO3_TARGET

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include <rex/platform/file.h>
#include <rex/ui/ui_system.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#endif

#include "decal_image.h"
#include "decals_window.h"
#include "larecomp_log.h"
#include "mc_engine/modloader/modsbrowser/mod_browser_ui.h"
#include "mc_engine/online/friends/friends.h"
#include "mc_engine/ui/hub.h"
#include "mc_engine/ui/imgui_theme.h"
#include "mc_engine/ui/overlay_support.h"
#include "profile/larecomp_profile_store.h"
#include "settings/larecomp_settings.h"

namespace fs = std::filesystem;

namespace larecomp {
namespace {

using decals::Bytes;
using decals::Decal;
using decals::Hash;
using decals::Library;
using decals::SharedBytes;
using Clock = std::chrono::steady_clock;

std::atomic<bool> g_open{false};
std::atomic<bool> g_open_asked{false};

constexpr float kNote = 17.0f;  // the smaller lines
constexpr float kSideWidth = 350.0f;
constexpr float kPreviewHeight = 206.0f;
constexpr float kTileHeight = 140.0f;
constexpr float kNameBar = 30.0f;
constexpr int kColumns = 4;
constexpr size_t kPicturesKept = 96;
constexpr const char* kKinds = "PNG, JPG, BMP, TGA, DDS, GIF or PSD";

constexpr ImU32 kTeal = IM_COL32(51, 214, 214, 255);
constexpr ImU32 kGlow = IM_COL32(66, 240, 230, 255);
constexpr ImU32 kYellow = IM_COL32(242, 227, 5, 255);
constexpr ImU32 kLight = IM_COL32(232, 232, 224, 255);
constexpr ImU32 kGray = IM_COL32(169, 169, 162, 255);
constexpr ImU32 kLine = IM_COL32(255, 255, 255, 36);

std::string Utf8(const fs::path& p) {
    const auto u = p.generic_u8string();
    return std::string(u.begin(), u.end());
}
fs::path FromUtf8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

// "sub/my car.png" -> "my car", "PNG"
std::string NameOf(const std::string& file) {
    const size_t from = file.rfind('/') + 1;  // npos + 1 is 0
    const size_t dot = file.rfind('.');
    return file.substr(from, dot == std::string::npos || dot < from ? dot : dot - from);
}
std::string KindOf(const std::string& file) {
    const size_t dot = file.rfind('.');
    std::string kind = dot == std::string::npos ? "" : file.substr(dot + 1);
    for (char& c : kind) c = char(std::toupper(static_cast<unsigned char>(c)));
    return kind;
}
bool Contains(std::string text, std::string part) {
    const auto lower = [](std::string& s) {
        for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    };
    lower(text), lower(part);
    return text.find(part) != std::string::npos;
}

// The live setting and larecomp.toml together, like the server browser's.
void SaveSetting(const char* name, const std::string& toml_value, const std::string& live_value) {
    larecomp::cvar::SetFlagByName(name, live_value);
    if (!profiles::EditConfig(rex::platform::GetExecutableFolder() / "larecomp.toml", {{name, toml_value}}))
        LARECOMP_APP_WARN("[decals] could not write {} to larecomp.toml", name);
}

#ifdef _WIN32
constexpr const char* kWhereDeleted = "The picture file goes to the Recycle Bin.";
bool RemoveFile(const fs::path& path) {
    std::error_code ec;
    if (!fs::exists(path, ec)) return !ec;
    std::wstring from = fs::path(path).make_preferred().wstring();
    from.push_back(L'\0');  // a list of names, ended by an empty one
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    const int failed = SHFileOperationW(&op);
    if (failed) LARECOMP_APP_WARN("[decals] cannot delete {} ({:#x})", Utf8(path), failed);
    return !failed && !op.fAnyOperationsAborted;
}
#else
constexpr const char* kWhereDeleted = "The picture file is removed from your PC.";
bool RemoveFile(const fs::path& path) {
    std::error_code ec;
    fs::remove(path, ec);
    return !ec;
}
#endif

// Files and pictures are read here, never while drawing. What a job returns runs on the
// thread that draws, at TakeResults.
class Worker {
 public:
    using Result = std::function<void()>;
    using Job = std::function<Result()>;

    Worker() : thread_([this] { Run(); }) {}
    ~Worker() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        thread_.join();
    }
    // What the player asked for goes before pictures to show.
    void Do(Job job) { Add(asked_, std::move(job)); }
    void Later(Job job) { Add(later_, std::move(job)); }
    void DropLater() {
        std::lock_guard<std::mutex> lock(mutex_);
        later_.clear();
    }
    void TakeResults() {
        std::vector<Result> results;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            results.swap(results_);
        }
        for (const Result& r : results) r();
    }

 private:
    void Add(std::deque<Job>& to, Job job) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            to.push_back(std::move(job));
        }
        wake_.notify_all();
    }
    void Run() {
#ifdef _WIN32
        // The shell wants it for the Recycle Bin.
        const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
#endif
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            wake_.wait(lock, [this] { return stop_ || !asked_.empty() || !later_.empty(); });
            // What was asked for is finished even when the game is closing.
            if (stop_ && asked_.empty()) break;
            std::deque<Job>& from = asked_.empty() ? later_ : asked_;
            const Job job = std::move(from.front());
            from.pop_front();
            lock.unlock();
            Result result = job();
            lock.lock();
            if (result) results_.push_back(std::move(result));
        }
#ifdef _WIN32
        lock.unlock();
        if (com) CoUninitialize();
#endif
    }

    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Job> asked_, later_;
    std::vector<Result> results_;
    bool stop_ = false;
    std::thread thread_;
};

// The pictures on screen, by hash, at one of two sizes.
class Pictures {
 public:
    enum Size { kSmall, kLarge };
    explicit Pictures(Worker& worker) : worker_(worker) {}

    // Null while it is being read, or when there is nothing to see. UI thread, in Draw.
    mcla::ui::IconTexture* Use(const Hash& hash, Size size, std::function<SharedBytes()> packed) {
        const Key key{hash, size};
        const auto [it, added] = all_.try_emplace(key);
        Picture& p = it->second;
        p.used = ImGui::GetFrameCount();
        if (added) {
            worker_.Later([this, key, size, packed = std::move(packed)]() -> Worker::Result {
                auto made = std::make_shared<decals::Preview>();
                const SharedBytes in = packed();
                Bytes picture;
                if (!in || !decals::UnpackBlocks(in->data(), in->size(), decals::kPictureBytes, picture) ||
                    !decals::MakePreview(picture, size == kLarge ? 316 : 150, size == kLarge ? 154 : 96, *made))
                    return {};
                return [this, key, made] {
                    if (const auto at = all_.find(key); at != all_.end()) at->second.made = made;
                };
            });
        }
        if (p.made) {
            p.texture = mcla::ui::IconTexture::Create(int(p.made->width), int(p.made->height), p.made->rgba.data());
            p.made.reset();
        }
        return p.texture.get();
    }

    // Once a frame before anything is drawn. `keep` false: the window is closed.
    void Trim(bool keep) {
        // Registered until the renderer has let go of its copy.
        std::erase_if(retiring_, [](const auto& t) {
            return t->Ref()._TexData->Status == ImTextureStatus_Destroyed;
        });
        const int frame = ImGui::GetFrameCount();
        while (all_.size() > (keep ? kPicturesKept : 0)) {
            const auto oldest = std::min_element(all_.begin(), all_.end(), [](const auto& a, const auto& b) {
                return a.second.used < b.second.used;
            });
            if (oldest->second.used >= frame - 1) break;
            if (auto& texture = oldest->second.texture) {
                auto* data = texture->Ref()._TexData;
                data->WantDestroyNextFrame = true;
                data->SetStatus(ImTextureStatus_WantDestroy);
                retiring_.push_back(std::move(texture));
            }
            all_.erase(oldest);
        }
    }

 private:
    using Key = std::pair<Hash, Size>;
    struct Picture {
        int used = 0;
        std::shared_ptr<decals::Preview> made;
        std::unique_ptr<mcla::ui::IconTexture> texture;
    };
    Worker& worker_;
    std::map<Key, Picture> all_;
    std::vector<std::unique_ptr<mcla::ui::IconTexture>> retiring_;
};

// ------------------------------------------------------------ drawing

void DrawPicture(ImDrawList* draw, mcla::ui::IconTexture* picture, ImVec2 low, ImVec2 high) {
    if (!picture) return;
    const float w = high.x - low.x, h = high.y - low.y;
    const float scale = std::min({1.0f, w / float(picture->width()), h / float(picture->height())});
    const ImVec2 size(float(picture->width()) * scale, float(picture->height()) * scale);
    const ImVec2 at(std::floor(low.x + (w - size.x) * 0.5f), std::floor(low.y + (h - size.y) * 0.5f));
    draw->AddImage(picture->Ref(), at, ImVec2(at.x + size.x, at.y + size.y));
}

// One line, cut with "..." at `right`.
void DrawLine(ImDrawList* draw, ImVec2 at, float right, ImU32 color, const std::string& text) {
    if (right <= at.x) return;
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    const ImVec2 size = ImGui::CalcTextSize(text.c_str());
    ImGui::RenderTextEllipsis(draw, at, ImVec2(right, at.y + size.y), right, text.c_str(), nullptr, &size);
    ImGui::PopStyleColor();
}

void DrawCentered(ImDrawList* draw, float x, float y, ImU32 color, const char* text) {
    draw->AddText(ImVec2(x - ImGui::CalcTextSize(text).x * 0.5f, y), color, text);
}

void DrawDashes(ImDrawList* draw, ImVec2 low, ImVec2 high, ImU32 color) {
    constexpr float kDash = 8.0f, kStep = 14.0f;
    for (float x = low.x; x < high.x; x += kStep) {
        const float end = std::min(x + kDash, high.x);
        draw->AddLine(ImVec2(x, low.y), ImVec2(end, low.y), color, 2.0f);
        draw->AddLine(ImVec2(x, high.y), ImVec2(end, high.y), color, 2.0f);
    }
    for (float y = low.y; y < high.y; y += kStep) {
        const float end = std::min(y + kDash, high.y);
        draw->AddLine(ImVec2(low.x, y), ImVec2(low.x, end), color, 2.0f);
        draw->AddLine(ImVec2(high.x, y), ImVec2(high.x, end), color, 2.0f);
    }
}

bool RedButton(const char* label, ImVec2 size = ImVec2(0, 0)) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.62f, 0.58f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 0.42f, 0.38f, 0.65f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.55f, 0.12f, 0.10f, 0.90f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.75f, 0.16f, 0.14f, 1.00f));
    const bool pressed = ImGui::Button(label, size);
    ImGui::PopStyleColor(4);
    return pressed;
}

// A button that stays lit while `on`.
bool LitButton(const char* label, bool on, ImVec2 size = ImVec2(0, 0)) {
    if (on) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    const bool pressed = ImGui::Button(label, size);
    if (on) ImGui::PopStyleColor();
    return pressed;
}

float ContentHeight() { return ImGui::GetContentRegionAvail().y - mcla::ui::PanelBottomReserve(); }

// ------------------------------------------------------------ the window

class DecalsDialog;
DecalsDialog* g_dialog = nullptr;  // UI thread

class DecalsDialog final : public mcla::ui::PanelDialog, public rex::ui::IUIEventListener {
 public:
    explicit DecalsDialog(rex::ui::IUISystem& ui) : ui_(&ui), pictures_(worker_), listening_(ui.AddEventListener(*this)) {
        g_dialog = this;
        hub::Register(hub::kDecals, {[] { if (g_dialog) g_dialog->Open_(); },
                                     [] { if (g_dialog) g_dialog->Close_(); },
                                     [] { return g_open.load(); }});
    }
    ~DecalsDialog() override {
        g_dialog = nullptr;
        g_open.store(false);
        pad_block_.Set(false);
    }

    // One event per file: they are taken together once no more come.
    void OnUIEvent(const rex::ui::UIEvent& event) override {
        if (event.GetType() != rex::ui::UIEvent::Type::kFileDrop || !g_open.load()) return;
        const auto* drop = event.As<rex::ui::FileDropEvent>();
        if (!drop) return;
        dropped_.push_back(drop->GetFilename());
        dropped_at_ = Clock::now();
    }
    void OnInputEvent(rex::InputEvent&) override {}

 protected:
    void OnDraw(ImGuiIO& io) override {
        if (g_open_asked.exchange(false) && !g_open.load()) hub::Show(hub::kDecals);
        const bool open = g_open.load();
        pictures_.Trim(open);
        worker_.TakeResults();
        if (!open) return;
        if (!dropped_.empty() && Clock::now() > dropped_at_ + std::chrono::milliseconds(150)) {
            page_ = Page::kMine;
            AddFiles(std::exchange(dropped_, {}));
        }
        Refresh();

        bool b_pressed = false;
        const bool pad = FeedBrowserGamepad(io, &b_pressed);
        if (pad) io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard;

        hub::PlaceWindow(io);
        const char* close_key = mcla::ui::CloseKeyLabel("decals");
        const bool keyboard = std::string_view(close_key) == "ESC";
        // On a pad the tile and the button are a press away; the keys have names only on a keyboard.
        std::vector<mcla::ui::Prompt> prompts;
        int add_at = -1, delete_at = -1;
        if (keyboard && page_ == Page::kMine) {
            add_at = int(prompts.size());
            prompts.push_back({"ADD", "INS", mcla::ui::kPromptX});
            if (Selected()) {
                delete_at = int(prompts.size());
                prompts.push_back({"DELETE", "DEL", IM_COL32(93, 93, 88, 255)});
            }
        }
        prompts.push_back({"CLOSE", close_key, mcla::ui::kPromptBack});

        ImGui::PushFont(nullptr, mcla::ui::kSmallSize);
        if (mcla::ui::BeginPanel(hub::kWindowId, hub::kTitle, mcla::ui::PanelIcon::kInfo,
                                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
                                     ImGuiWindowFlags_NoScrollWithMouse,
                                 prompts)) {
            if (std::exchange(first_frame_, false)) ImGui::SetWindowFocus();
            hub::TabStrip(hub::kDecals);
            DrawPages();
            switch (page_) {
                case Page::kMine: DrawMine(); break;
                case Page::kRoom: DrawRoom(); break;
                case Page::kOptions: DrawOptions(); break;
            }
            DrawFooter();
            DrawToast();
        }
        const int clicked = mcla::ui::EndPanel();
        ImGui::PopFont();

        const bool typing = ImGui::GetIO().WantTextInput;
        const auto pressed = [&](ImGuiKey key) { return !typing && ImGui::IsKeyPressed(key, false); };
        if (page_ == Page::kMine) {
            if ((clicked >= 0 && clicked == add_at) || pressed(ImGuiKey_Insert)) PickFiles(0);
            if (((clicked >= 0 && clicked == delete_at) || pressed(ImGuiKey_Delete)) && Selected())
                asking_ = true, renaming_ = false;
        }
        const bool back = (b_pressed && !typing) || pressed(ImGuiKey_Escape);
        if (back && (asking_ || renaming_ || reporting_ != Hash{})) {
            asking_ = renaming_ = false;
            reporting_ = {};
        }
        else if (hub::CloseKeyPressed() || clicked + 1 == int(prompts.size()) || back)
            Close_();
        else
            hub::Apply();
    }

 private:
    enum class Page { kMine, kRoom, kOptions };

    void Open_() {
        g_open.store(true);
        pad_block_.Set(true);
        first_frame_ = true;
        next_look_ = {};
        asking_ = renaming_ = false;
        reporting_ = {};
        LARECOMP_APP_INFO("[decals] window opened");
    }

    void Close_() {
        g_open.store(false);
        pad_block_.Set(false);
        worker_.DropLater();
        dropped_.clear();
        toast_.clear();
        auto& io = ui_->GetImGuiIO();
        io.ConfigFlags &= ~(ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard);
        io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
        ReleaseBrowserGamepad();
    }

    // ---- what is shown

    void Refresh() {
        const auto now = Clock::now();
        if (now < next_look_) return;
        next_look_ = now + std::chrono::milliseconds(250);
        listed_ = decals::MyDecals().Listed();
        // The newest first: what was just added is in sight.
        std::reverse(listed_.begin(), listed_.end());
        have_.clear();
        for (const Decal& d : listed_) have_.insert(d.hash);
        view_ = decals::GetWindowView();
        // The car left with the question open.
        if (std::none_of(view_.room.begin(), view_.room.end(), [&](const decals::RoomCar& c) {
                return std::any_of(c.decals.begin(), c.decals.end(),
                                   [&](const decals::WornDecal& w) { return w.state.hash == reporting_; });
            }))
            reporting_ = {};
        if (!Selected()) {
            selected_ = listed_.empty() ? 0 : listed_[std::min(selected_at_, listed_.size() - 1)].index;
            asking_ = renaming_ = false;
        }
        for (size_t i = 0; i < listed_.size(); ++i)
            if (listed_[i].index == selected_) selected_at_ = i;
        if (now >= next_slow_look_) {
            next_slow_look_ = now + std::chrono::seconds(1);
            friends_.clear();
            if (!view_.room.empty())
                for (const auto& f : friends::GetView().friends) friends_.insert(f.xuid);
            if (page_ == Page::kOptions) AskDownloadedSize();
        }
    }
    void LookAgain() { next_look_ = {}; }

    const Decal* Selected() const {
        for (const Decal& d : listed_)
            if (d.index == selected_) return &d;
        return nullptr;
    }

    void Select(uint32_t index) {
        selected_ = index;
        asking_ = renaming_ = false;
        LookAgain();
    }

    void AskDownloadedSize() {
        if (std::exchange(size_asked_, true)) return;
        worker_.Do([this]() -> Worker::Result {
            const uint64_t size = decals::DownloadedSize();
            return [this, size] {
                downloaded_ = size;
                size_asked_ = false;
            };
        });
    }

    void Say(std::string text) {
        toast_ = std::move(text);
        toast_until_ = Clock::now() + std::chrono::milliseconds(3200);
    }

    // ---- what the player asks for

    static std::string Refusal(Library::Added why) {
        switch (why) {
            case Library::Added::kAlready: return "You already have this picture.";
            case Library::Added::kNotPicture: return std::string("The game cannot read this file. Use ") + kKinds + ".";
            case Library::Added::kFull: return "There is no room for more decals. Delete one first.";
            case Library::Added::kDisk: return "The file could not be written or changed.";
            case Library::Added::kYes: break;
        }
        return {};
    }

    void AddFiles(std::vector<fs::path> files) {
        if (files.empty()) return;
        worker_.Do([this, files = std::move(files)]() -> Worker::Result {
            size_t added = 0;
            uint32_t show = 0;
            Library::Added refused = Library::Added::kYes;
            for (const fs::path& file : files) {
                Decal d;
                const Library::Added a = decals::MyDecals().Add(file, d);
                if (a != Library::Added::kYes) refused = a;
                // The last one added, or one the player already had when none was.
                if (a == Library::Added::kYes || (d.index && !added)) show = d.index;
                added += a == Library::Added::kYes;
            }
            decals::MyDecalsChanged();
            const size_t left = files.size() - added;
            return [this, added, left, show, refused] {
                if (show) {
                    Select(show);
                    search_[0] = 0;
                    to_top_ = added > 0;
                }
                if (!added) {
                    Say(Refusal(refused));
                    return;
                }
                std::string text = std::to_string(added) + (added > 1 ? " pictures" : " picture") + " added.";
                text += left ? " " + std::to_string(left) + " left out: " + Refusal(refused)
                             : std::string(" Ready in the vinyl editor.");
                Say(std::move(text));
            };
        });
    }

    void ReplaceWith(uint32_t index, const fs::path& file) {
        worker_.Do([this, index, file]() -> Worker::Result {
            const Library::Added a = decals::MyDecals().Replace(index, file, RemoveFile);
            decals::MyDecalsChanged();
            return [this, a] {
                LookAgain();
                Say(a == Library::Added::kYes ? "Picture replaced. Cars that wear it follow." : Refusal(a));
            };
        });
    }

    // `replace`: one picture for that decal instead of new ones. The system's dialog waits
    // on this thread, so it is opened between frames.
    void PickFiles(uint32_t replace) {
        if (std::exchange(picking_, true)) return;
        ui_->PostTask([ui = ui_, replace] {
            rex::ui::FileDialogConfig config;
            config.mode = replace ? rex::ui::FileDialogConfig::Mode::kOpenFile
                                  : rex::ui::FileDialogConfig::Mode::kOpenFiles;
            config.title = replace ? "Replace picture" : "Add pictures";
            config.filters = {{"Pictures", "png;jpg;jpeg;bmp;tga;dds;gif;psd"}};
            auto files = ui->ShowFileDialog(config);
            if (!g_dialog) return;
            g_dialog->picking_ = false;
            if (!files) {
                LARECOMP_APP_WARN("[decals] no file dialog");
                g_dialog->Say("The file window could not be opened. Drop the pictures here instead.");
            } else if (!files->empty()) {
                if (replace) g_dialog->ReplaceWith(replace, files->front());
                else g_dialog->AddFiles(std::move(*files));
            }
        });
    }

    void Rename(uint32_t index, std::string name) {
        worker_.Do([this, index, name = std::move(name)]() -> Worker::Result {
            const Library::Renamed r = decals::MyDecals().Rename(index, name);
            return [this, r] {
                LookAgain();
                if (r == Library::Renamed::kBadName) Say("A file cannot have this name.");
                if (r == Library::Renamed::kTaken) Say("Another picture has this name.");
                if (r == Library::Renamed::kDisk) Say("The file could not be renamed.");
            };
        });
    }

    void Delete(const Decal& d) {
        worker_.Do([this, index = d.index, name = NameOf(d.file)]() -> Worker::Result {
            const bool gone = decals::MyDecals().Remove(index, RemoveFile);
            return [this, gone, name] {
                LookAgain();
                Say(gone ? "Deleted " + name : "The file could not be deleted.");
            };
        });
    }

    void SaveFromRoom(uint32_t index, const std::string& player) {
        worker_.Do([this, index, player]() -> Worker::Result {
            const bool saved = decals::SaveWorn(index, player);
            return [this, saved] {
                LookAgain();
                Say(saved ? "Saved to my decals" : "This decal could not be saved.");
            };
        });
    }

    void OpenFolder() {
#ifdef _WIN32
        const fs::path folder = decals::MyDecals().pictures();
        std::error_code ec;
        fs::create_directories(folder, ec);
        ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#endif
    }

    // ---- the pages

    void DrawPages() {
        size_t worn = 0;
        for (const auto& car : view_.room) worn += car.decals.size();
        PageTab("My decals", int(listed_.size()), Page::kMine);
        ImGui::SameLine(0.0f, 4.0f);
        PageTab("In this room", int(worn), Page::kRoom);
        ImGui::SameLine(0.0f, 4.0f);
        PageTab("Options", -1, Page::kOptions);
        if (page_ == Page::kMine && !listed_.empty()) {
            ImGui::SameLine();
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - kSideWidth + 16.0f);
            ImGui::SetNextItemWidth(kSideWidth - 16.0f);
            ImGui::InputTextWithHint("##search", "Search decals...", search_, sizeof(search_));
        }
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(at.x, at.y - 4.0f),
                                            ImVec2(at.x + ImGui::GetContentRegionAvail().x, at.y - 4.0f), kLine);
        ImGui::Dummy(ImVec2(0, 1));
    }

    void PageTab(const char* label, int count, Page page) {
        const std::string number = count < 0 ? "" : std::to_string(count);
        const float text_w = ImGui::CalcTextSize(label).x;
        const float w = text_w + 24.0f + (number.empty() ? 0.0f : ImGui::CalcTextSize(number.c_str()).x + 8.0f);
        const float h = ImGui::GetFrameHeight();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        if (ImGui::InvisibleButton(label, ImVec2(w, h), ImGuiButtonFlags_EnableNav) && page_ != page) {
            page_ = page;
            asking_ = renaming_ = false;
            reporting_ = {};
            next_slow_look_ = {};
            LookAgain();
        }
        const bool on = page_ == page;
        ImDrawList* draw = ImGui::GetWindowDrawList();
        if (on) {
            draw->AddRectFilledMultiColor(at, ImVec2(at.x + w, at.y + h), 0, 0, IM_COL32(28, 155, 152, 107),
                                          IM_COL32(28, 155, 152, 107));
            draw->AddRectFilled(ImVec2(at.x, at.y + h - 2.0f), ImVec2(at.x + w, at.y + h), kTeal);
        }
        const float y = at.y + ImGui::GetStyle().FramePadding.y;
        draw->AddText(ImVec2(at.x + 12.0f, y), on || ImGui::IsItemHovered() ? IM_COL32_WHITE : IM_COL32(196, 196, 188, 255),
                      label);
        if (!number.empty()) draw->AddText(ImVec2(at.x + 20.0f + text_w, y), kTeal, number.c_str());
    }

    void DrawMine() {
        const float height = ContentHeight();
        if (listed_.empty()) {
            DrawEmpty(height, "No decals yet", "Drop pictures anywhere on this window,",
                      "or pick them from your PC. No restart needed.");
            const float w = 180.0f;
            ImGui::SetCursorPosX((ImGui::GetWindowWidth() - w) * 0.5f);
            if (ImGui::Button("Add pictures", ImVec2(w, 0))) PickFiles(0);
            return;
        }
        const float gap = 16.0f;
        ImGui::BeginChild("##grid", ImVec2(ImGui::GetContentRegionAvail().x - kSideWidth - gap, height),
                          ImGuiChildFlags_NavFlattened);
        if (std::exchange(to_top_, false)) ImGui::SetScrollY(0.0f);
        DrawGrid();
        ImGui::EndChild();
        ImGui::SameLine(0.0f, gap);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(at, ImVec2(at.x, at.y + height), kLine);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + gap);
        ImGui::BeginChild("##side", ImVec2(0, height), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoScrollbar);
        if (const Decal* d = Selected()) DrawSide(Decal(*d));
        ImGui::EndChild();
    }

    // Where the next tile goes: rows of `columns`, whatever the font.
    struct Grid {
        ImVec2 origin;
        ImVec2 tile;
        int columns;
        float gap = 10.0f;
        int next = 0;
        ImVec2 Place() {
            const int i = next++;
            const ImVec2 at(origin.x + float(i % columns) * (tile.x + gap),
                            origin.y + float(i / columns) * (tile.y + gap));
            ImGui::SetCursorScreenPos(at);
            return at;
        }
    };
    static Grid MakeGrid(int columns, float tile_height) {
        const ImVec2 at = ImGui::GetCursorScreenPos();
        Grid g{ImVec2(at.x + 2.0f, at.y + 2.0f), {}, columns};
        // The scrollbar's room is kept, so the tiles do not move when it comes.
        const float room = ImGui::GetWindowWidth() - ImGui::GetStyle().ScrollbarSize - 8.0f;
        g.tile = ImVec2(std::floor((room - g.gap * float(columns - 1)) / float(columns)), tile_height);
        return g;
    }

    void DrawGrid() {
        ImDrawList* draw = ImGui::GetWindowDrawList();
        Grid grid = MakeGrid(kColumns, kTileHeight);
        {
            const ImVec2 at = grid.Place();
            const ImVec2 end(at.x + grid.tile.x, at.y + grid.tile.y);
            if (ImGui::InvisibleButton("##add", grid.tile, ImGuiButtonFlags_EnableNav)) PickFiles(0);
            const bool hot = ImGui::IsItemHovered();
            draw->AddRectFilled(at, end, hot ? IM_COL32(242, 227, 5, 31) : IM_COL32(242, 227, 5, 13), 6.0f);
            DrawDashes(draw, ImVec2(at.x + 2, at.y + 2), ImVec2(end.x - 2, end.y - 2),
                       hot ? kYellow : IM_COL32(242, 227, 5, 166));
            const float x = at.x + grid.tile.x * 0.5f;
            draw->AddRectFilled(ImVec2(x - 14, at.y + 41), ImVec2(x + 14, at.y + 46), kYellow);
            draw->AddRectFilled(ImVec2(x - 2.5f, at.y + 29.5f), ImVec2(x + 2.5f, at.y + 57.5f), kYellow);
            DrawCentered(draw, x, at.y + 71, kYellow, "Add pictures");
            ImGui::PushFont(nullptr, 16.0f);
            DrawCentered(draw, x, at.y + 97, IM_COL32(196, 196, 188, 255), "or drop them here");
            ImGui::PopFont();
        }
        for (const Decal& d : listed_) {
            const std::string name = NameOf(d.file);
            if (search_[0] && !Contains(name, search_)) continue;
            const ImVec2 at = grid.Place();
            const ImVec2 end(at.x + grid.tile.x, at.y + grid.tile.y);
            ImGui::PushID(int(d.index));
            if (ImGui::InvisibleButton("##tile", grid.tile, ImGuiButtonFlags_EnableNav)) Select(d.index);
            ImGui::PopID();
            if (!ImGui::IsRectVisible(at, end)) continue;
            const bool on = d.index == selected_, hot = ImGui::IsItemHovered();
            const float bar = end.y - kNameBar;
            draw->AddRectFilled(at, ImVec2(end.x, bar), IM_COL32(59, 61, 66, 255), 6.0f, ImDrawFlags_RoundCornersTop);
            DrawPicture(draw,
                        pictures_.Use(d.hash, Pictures::kSmall,
                                      [hash = d.hash] { return decals::MyDecals().store().Packed(hash); }),
                        ImVec2(at.x + 9, at.y + 7), ImVec2(end.x - 9, bar - 7));
            if (on) {
                draw->AddRectFilled(ImVec2(at.x, bar), end, IM_COL32(20, 122, 120, 255), 6.0f,
                                    ImDrawFlags_RoundCornersBottom);
                draw->AddRect(ImVec2(at.x - 1, at.y - 1), ImVec2(end.x + 1, end.y + 1), kGlow, 7.0f, 0, 2.0f);
            } else {
                draw->AddRectFilled(ImVec2(at.x, bar), end, IM_COL32(8, 8, 8, 204), 6.0f, ImDrawFlags_RoundCornersBottom);
                draw->AddRect(at, end, hot ? IM_COL32(66, 240, 230, 179) : IM_COL32(214, 214, 207, 56), 6.0f);
            }
            ImGui::PushFont(nullptr, kNote);
            float right = end.x - 9.0f;
            const float y = bar + (kNameBar - ImGui::GetFontSize()) * 0.5f;
            if (view_.mine.contains(d.index)) {
                const float w = ImGui::CalcTextSize("On car").x;
                draw->AddText(ImVec2(right - w, y), on ? IM_COL32_WHITE : kTeal, "On car");
                right -= w + 8.0f;
            }
            DrawLine(draw, ImVec2(at.x + 9.0f, y), right, on ? IM_COL32_WHITE : kLight, name);
            ImGui::PopFont();
        }
        // The last row ends inside the child, whatever was placed last.
        const int rows = (grid.next + kColumns - 1) / kColumns;
        ImGui::SetCursorScreenPos(ImVec2(grid.origin.x, grid.origin.y + float(rows) * (grid.tile.y + grid.gap)));
        ImGui::Dummy(ImVec2(1, 1));
        if (search_[0] && grid.next == 1) ImGui::TextDisabled("No decal has this name.");
    }

    void DrawPreview(const Decal& d) {
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const ImVec2 end(at.x + ImGui::GetContentRegionAvail().x, at.y + kPreviewHeight);
        static constexpr ImU32 kGrounds[] = {IM_COL32(85, 87, 92, 255), IM_COL32(12, 12, 14, 255),
                                             IM_COL32(217, 217, 210, 255), IM_COL32(141, 17, 22, 255)};
        if (ground_) {
            draw->AddRectFilled(at, end, kGrounds[ground_], 6.0f);
        } else {
            draw->AddRectFilled(at, end, IM_COL32(57, 59, 63, 255), 6.0f);
            draw->PushClipRect(at, end, true);
            constexpr float kCell = 11.0f;
            for (int y = 0; at.y + float(y) * kCell < end.y; ++y)
                for (int x = y % 2; at.x + float(x) * kCell < end.x; x += 2) {
                    const ImVec2 c(at.x + float(x) * kCell, at.y + float(y) * kCell);
                    draw->AddRectFilled(c, ImVec2(c.x + kCell, c.y + kCell), IM_COL32(75, 77, 82, 255));
                }
            draw->PopClipRect();
        }
        draw->AddRect(at, end, IM_COL32(214, 214, 207, 77), 6.0f);
        DrawPicture(draw,
                    pictures_.Use(d.hash, Pictures::kLarge,
                                  [hash = d.hash] { return decals::MyDecals().store().Packed(hash); }),
                    ImVec2(at.x + 10, at.y + 10), ImVec2(end.x - 10, end.y - 40));
        for (int i = 0; i < 4; ++i) {
            const ImVec2 c(end.x - 20.0f - float(3 - i) * 30.0f, end.y - 20.0f);
            ImGui::SetCursorScreenPos(ImVec2(c.x - 12, c.y - 12));
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("##ground", ImVec2(24, 24), ImGuiButtonFlags_EnableNav)) ground_ = i;
            ImGui::PopID();
            draw->AddCircleFilled(c, 11.0f, kGrounds[i]);
            draw->AddCircle(c, 11.0f, ground_ == i ? kGlow : IM_COL32(255, 255, 255, 153), 0, ground_ == i ? 2.5f : 1.0f);
        }
        ImGui::SetCursorScreenPos(ImVec2(at.x, end.y));
        ImGui::Dummy(ImVec2(1, 5));
    }

    static void Row(const char* label, const std::string& value, ImU32 color = kLight) {
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x, h = ImGui::GetFontSize() + 13.0f;
        draw->AddText(ImVec2(at.x, at.y + 6), IM_COL32(154, 154, 147, 255), label);
        draw->AddText(ImVec2(at.x + w - ImGui::CalcTextSize(value.c_str()).x, at.y + 6), color, value.c_str());
        draw->AddLine(ImVec2(at.x, at.y + h), ImVec2(at.x + w, at.y + h), IM_COL32(255, 255, 255, 26));
        ImGui::Dummy(ImVec2(w, h - ImGui::GetStyle().ItemSpacing.y + 1.0f));
    }

    void DrawSide(const Decal& d) {
        DrawPreview(d);
        const float w = ImGui::GetContentRegionAvail().x, gap = 8.0f, half = std::floor((w - gap) * 0.5f);
        if (renaming_) {
            ImGui::SetNextItemWidth(w - 64.0f - gap);
            if (std::exchange(focus_name_, false)) ImGui::SetKeyboardFocusHere();
            const bool enter = ImGui::InputText("##name", name_, sizeof(name_),
                                                ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
            const bool escaped = ImGui::IsItemDeactivated() && ImGui::IsKeyPressed(ImGuiKey_Escape, false);
            ImGui::SameLine(0.0f, gap);
            if (ImGui::Button("OK", ImVec2(64, 0)) || enter) {
                if (NameOf(d.file) != name_) Rename(d.index, name_);
                renaming_ = false;
            }
            if (escaped) renaming_ = false;
        } else {
            ImGui::PushFont(nullptr, mcla::ui::kBodySize);
            const ImVec2 at = ImGui::GetCursorScreenPos();
            DrawLine(ImGui::GetWindowDrawList(), at, at.x + w, kYellow, NameOf(d.file));
            ImGui::Dummy(ImVec2(w, ImGui::GetFontSize()));
            ImGui::PopFont();
        }
        const auto worn = view_.mine.find(d.index);
        const uint32_t layers = worn == view_.mine.end() ? 0 : worn->second;
        ImGui::PushFont(nullptr, 18.0f);
        if (!asking_) {
            Row("File", KindOf(d.file));
            Row("Size", SizeOf(d));
        }
        Row("On this car", layers ? std::to_string(layers) + (layers > 1 ? " layers" : " layer") : "Not used",
            layers ? kTeal : kLight);
        ImGui::PopFont();

        const float line = ImGui::GetFrameHeight();
        const float bottom = ImGui::GetWindowHeight();
        if (asking_) {
            const float h = 168.0f;
            ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY(), bottom - h));
            const ImVec2 at = ImGui::GetCursorScreenPos();
            ImDrawList* draw = ImGui::GetWindowDrawList();
            draw->AddRectFilled(at, ImVec2(at.x + w, at.y + h), IM_COL32(120, 25, 20, 56), 6.0f);
            draw->AddRect(at, ImVec2(at.x + w, at.y + h), IM_COL32(255, 106, 96, 153), 6.0f);
            const float left = ImGui::GetCursorPosX() + 12.0f, top = ImGui::GetCursorPosY();
            ImGui::SetCursorPos(ImVec2(left, top + 11.0f));
            ImGui::TextColored(mcla::ui::kColorBad, "Delete this decal?");
            ImGui::PushFont(nullptr, kNote);
            if (layers) {
                ImGui::SetCursorPosX(left);
                ImGui::TextUnformatted("This car keeps wearing it.");
            }
            ImGui::SetCursorPosX(left);
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w - 24.0f);
            ImGui::TextUnformatted(kWhereDeleted);
            ImGui::PopTextWrapPos();
            ImGui::PopFont();
            ImGui::SetCursorPos(ImVec2(left, top + h - line - 12.0f));
            const float each = std::floor((w - 24.0f - gap) * 0.5f);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.62f, 0.13f, 0.11f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.78f, 0.17f, 0.15f, 1.0f));
            const bool yes = ImGui::Button("Delete##yes", ImVec2(each, 0));
            ImGui::PopStyleColor(2);
            ImGui::SameLine(0.0f, gap);
            const bool no = ImGui::Button("Keep it", ImVec2(each, 0));
            ImGui::SetItemDefaultFocus();
            if (yes) Delete(d);
            if (yes || no) asking_ = false;
            return;
        }
        ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY(), bottom - 2.0f * line - gap));
        if (ImGui::Button("Rename", ImVec2(half, 0))) {
            std::snprintf(name_, sizeof(name_), "%s", NameOf(d.file).c_str());
            renaming_ = focus_name_ = true;
        }
        ImGui::SameLine(0.0f, gap);
        if (ImGui::Button("Replace picture", ImVec2(half, 0))) PickFiles(d.index);
        ImGui::SetCursorPosY(bottom - line);
        if (RedButton("Delete", ImVec2(w, 0))) asking_ = true;
    }

    // Of the file the player gave, read once per picture.
    std::string SizeOf(const Decal& d) {
        const auto [it, added] = sizes_.try_emplace(d.hash);
        if (added) {
            worker_.Do([this, hash = d.hash, path = decals::MyDecals().pictures() / FromUtf8(d.file)]() -> Worker::Result {
                std::ifstream f(path, std::ios::binary);
                const Bytes data(std::istreambuf_iterator<char>(f), {});
                uint32_t w = 0, h = 0;
                std::string text = decals::PictureSize(data, w, h) ? std::to_string(w) + " x " + std::to_string(h) : "-";
                return [this, hash, text = std::move(text)] { sizes_[hash] = text; };
            });
        }
        return it->second;
    }

    static void DrawEmpty(float height, const char* title, const char* first, const char* second = nullptr) {
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + height * 0.5f - 90.0f);
        const auto line = [](const char* text, ImU32 color) {
            ImGui::SetCursorPosX((ImGui::GetWindowWidth() - ImGui::CalcTextSize(text).x) * 0.5f);
            ImGui::PushStyleColor(ImGuiCol_Text, color);
            ImGui::TextUnformatted(text);
            ImGui::PopStyleColor();
        };
        if (title) {
            ImGui::PushFont(nullptr, 30.0f);
            line(title, kYellow);
            ImGui::PopFont();
            ImGui::Dummy(ImVec2(1, 4));
        }
        line(first, IM_COL32(185, 185, 177, 255));
        if (second) line(second, IM_COL32(185, 185, 177, 255));
        ImGui::Dummy(ImVec2(1, 8));
    }

    void DrawRoom() {
        const float height = ContentHeight();
        if (view_.room.empty()) {
            DrawEmpty(height, "Nobody here", "Join a room to see the decals of the players in it.");
            return;
        }
        const auto picked = std::find_if(view_.room.begin(), view_.room.end(),
                                         [&](const decals::RoomCar& c) { return c.number == player_; });
        const decals::RoomCar& car = picked == view_.room.end() ? view_.room.front() : *picked;
        player_ = car.number;

        ImGui::BeginChild("##players", ImVec2(330, height), ImGuiChildFlags_NavFlattened);
        for (const decals::RoomCar& c : view_.room) DrawPlayer(c, c.number == car.number);
        ImGui::EndChild();
        ImGui::SameLine(0.0f, 16.0f);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(at, ImVec2(at.x, at.y + height), kLine);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 16.0f);
        ImGui::BeginChild("##worn", ImVec2(0, height), ImGuiChildFlags_NavFlattened);
        DrawWorn(car);
        ImGui::EndChild();
    }

    void DrawPlayer(const decals::RoomCar& c, bool on) {
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const ImVec2 end(at.x + ImGui::GetContentRegionAvail().x, at.y + 48.0f);
        ImGui::PushID(int(c.number ^ (c.number >> 32)));
        if (ImGui::InvisibleButton("##player", ImVec2(end.x - at.x, end.y - at.y), ImGuiButtonFlags_EnableNav)) {
            player_ = c.number;
            reporting_ = {};
        }
        ImGui::PopID();
        if (ImGui::IsItemHovered() && !on) draw->AddRectFilled(at, end, IM_COL32(255, 255, 255, 13));
        const ImU32 color = mcla::ui::DrawListRow(draw, at, end, on);
        const float y = at.y + (48.0f - ImGui::GetFontSize()) * 0.5f;
        const std::string count = c.decals.empty() ? "-" : std::to_string(c.decals.size());
        float right = end.x - 12.0f - ImGui::CalcTextSize(count.c_str()).x;
        draw->AddText(ImVec2(right, y), kTeal, count.c_str());
        right -= 12.0f;
        if (friends_.contains(c.number)) {
            ImGui::PushFont(nullptr, 16.0f);
            right -= ImGui::CalcTextSize("Friend").x;
            draw->AddText(ImVec2(right, y + 2.0f), kYellow, "Friend");
            ImGui::PopFont();
            right -= 8.0f;
        }
        DrawLine(draw, ImVec2(at.x + 28.0f, y), right, color, c.name);
        ImGui::SetCursorScreenPos(ImVec2(at.x, end.y));
    }

    void DrawWorn(const decals::RoomCar& car) {
        const bool closed = std::any_of(car.decals.begin(), car.decals.end(),
                                        [](const decals::WornDecal& d) { return !d.state.saving; });
        ImGui::PushFont(nullptr, mcla::ui::kBodySize);
        ImGui::TextColored(mcla::ui::kColorYellow, "%s", car.name.c_str());
        ImGui::PopFont();
        if (car.decals.empty()) {
            DrawEmpty(ImGui::GetWindowHeight() - 40.0f, nullptr, "No custom decals on this car.");
            return;
        }
        const char* rule = closed ? "Does not let others save" : "Lets others save";
        ImGui::SameLine();
        ImGui::PushFont(nullptr, 18.0f);
        ImGui::SetCursorPosX(ImGui::GetWindowWidth() - ImGui::CalcTextSize(rule).x - 8.0f);
        ImGui::TextDisabled("%s", rule);
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(1, 2));

        ImDrawList* draw = ImGui::GetWindowDrawList();
        constexpr int kAcross = 3;
        constexpr float kPicture = 112.0f;
        const float line = ImGui::GetFrameHeight();
        Grid grid = MakeGrid(kAcross, kPicture + line + 14.0f);
        for (const decals::WornDecal& w : car.decals) {
            const auto& s = w.state;
            const ImVec2 at = grid.Place();
            const ImVec2 end(at.x + grid.tile.x, at.y + grid.tile.y);
            const bool known = s.hash != Hash{};
            const bool reported = known && (s.reported || reported_.contains(s.hash)), mine = known && have_.contains(s.hash);
            const bool visible = known && s.here && s.shown && !reported;
            draw->AddRectFilled(at, end, IM_COL32(30, 31, 33, 191), 6.0f);
            draw->AddRectFilled(at, ImVec2(end.x, at.y + kPicture),
                                visible ? IM_COL32(59, 61, 66, 255) : IM_COL32(22, 23, 25, 255), 6.0f,
                                ImDrawFlags_RoundCornersTop);
            const bool asking = known && !reported && reporting_ == s.hash;
            draw->AddRect(at, end, asking ? IM_COL32(255, 106, 96, 153) : IM_COL32(214, 214, 207, 56), 6.0f);
            if (asking) {
                const float middle = (at.x + end.x) * 0.5f, y = at.y + kPicture * 0.5f;
                draw->AddRectFilled(at, ImVec2(end.x, at.y + kPicture), IM_COL32(120, 25, 20, 56), 6.0f,
                                    ImDrawFlags_RoundCornersTop);
                DrawCentered(draw, middle, y - 24.0f, ImGui::GetColorU32(mcla::ui::kColorBad), "Report this decal?");
                ImGui::PushFont(nullptr, kNote);
                DrawCentered(draw, middle, y + 4.0f, kLight, "You stop seeing it.");
                ImGui::PopFont();
            } else if (visible) {
                DrawPicture(draw,
                            pictures_.Use(s.hash, Pictures::kSmall,
                                          [index = w.index] { return decals::WornPicture(index); }),
                            ImVec2(at.x + 10, at.y + 8), ImVec2(end.x - 10, at.y + kPicture - 8));
            } else {
                ImGui::PushFont(nullptr, kNote);
                DrawCentered(draw, (at.x + end.x) * 0.5f, at.y + kPicture * 0.5f - 9.0f, kGray,
                             reported    ? "Reported"
                             : s.blocked ? "Blocked by the server"
                             : !s.shown  ? "Hidden in Options"
                             : s.gone    ? "Not on the server"
                                         : "Downloading...");
                ImGui::PopFont();
            }
            ImGui::PushID(int(w.index));
            const float each = std::floor((grid.tile.x - 20.0f) * 0.5f);
            ImGui::SetCursorScreenPos(ImVec2(at.x + 7, at.y + kPicture + 7));
            if (asking) {
                // Cancel takes the place of Report, so a double click reports nothing.
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.62f, 0.13f, 0.11f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.78f, 0.17f, 0.15f, 1.0f));
                const bool yes = ImGui::Button("Report##yes", ImVec2(each, 0));
                ImGui::PopStyleColor(2);
                ImGui::SameLine(0.0f, 6.0f);
                const bool no = ImGui::Button("Cancel", ImVec2(each, 0));
                if (yes) {
                    decals::ReportWorn(w.index);
                    reported_.insert(s.hash);
                    Say("Reported to the server");
                }
                if (yes || no) reporting_ = {};
                ImGui::PopID();
                continue;
            }
            ImGui::BeginDisabled(!visible || mine || !s.saving);
            if (LitButton(mine ? "Saved" : "Save", mine, ImVec2(each, 0))) SaveFromRoom(w.index, car.name);
            ImGui::EndDisabled();
            ImGui::SameLine(0.0f, 6.0f);
            ImGui::BeginDisabled(!known || reported);
            if (RedButton(reported ? "Reported" : "Report", ImVec2(each, 0))) reporting_ = s.hash;
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        const int rows = (grid.next + kAcross - 1) / kAcross;
        ImGui::SetCursorScreenPos(ImVec2(grid.origin.x, grid.origin.y + float(rows) * (grid.tile.y + grid.gap)));
        ImGui::Dummy(ImVec2(1, 1));
    }

    // A setting: what it is on the left, `width` of controls on the right.
    template <class Controls>
    static void Option(const char* title, const char* note, float width, Controls controls, bool last = false) {
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x, h = 71.0f;
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddText(ImVec2(at.x, at.y + 11), kLight, title);
        ImGui::PushFont(nullptr, kNote);
        draw->AddText(ImVec2(at.x, at.y + 39), kGray, note);
        ImGui::PopFont();
        ImGui::SetCursorScreenPos(ImVec2(at.x + w - width, at.y + (h - ImGui::GetFrameHeight()) * 0.5f));
        controls();
        if (!last) draw->AddLine(ImVec2(at.x, at.y + h), ImVec2(at.x + w, at.y + h), kLine);
        ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + h + 1.0f));
        ImGui::Dummy(ImVec2(1, 0));
        ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + h + 1.0f));
    }

    static void OnOff(const char* id, bool on, const char* setting) {
        ImGui::PushID(id);
        if (LitButton(on ? "On" : "Off", on, ImVec2(76, 0)))
            SaveSetting(setting, on ? "false" : "true", on ? "false" : "true");
        ImGui::PopID();
    }

    void DrawOptions() {
        namespace set = larecomp::settings;
        hub::BeginColumn("##options", 900.0f, ContentHeight());
        Option("Show decals from", "Whose custom decals are downloaded and shown on their cars.", 390.0f, [] {
            static constexpr std::array<std::pair<const char*, const char*>, 3> kWho{
                {{"Everyone", "everyone"}, {"Friends only", "friends"}, {"Nobody", "nobody"}}};
            const std::string now = set::decals_show.Get();
            for (size_t i = 0; i < kWho.size(); ++i) {
                if (i) ImGui::SameLine(0.0f, 2.0f);
                if (LitButton(kWho[i].first, now == kWho[i].second, ImVec2(i == 1 ? 146.0f : 120.0f, 0)))
                    SaveSetting("decals_show", profiles::QuoteTomlString(kWho[i].second), kWho[i].second);
            }
        });
        Option("Keep downloaded", "Cars you meet again show their decals at once. These never appear in your garage.",
               76.0f, [] { OnOff("keep", set::decals_keep.Get(), "decals_keep"); });
        const int limit = int(set::decals_cache_mb.Get());
        Option("Space limit", "The ones not seen for longest are deleted first.", 190.0f, [&] {
            const auto step = [&](const char* label, int by) {
                ImGui::PushItemFlag(ImGuiItemFlags_ButtonRepeat, true);
                if (ImGui::Button(label, ImVec2(40, 0))) {
                    const std::string to = std::to_string(std::clamp(limit + by, 50, 4000));
                    SaveSetting("decals_cache_mb", to, to);
                }
                ImGui::PopItemFlag();
            };
            step("-", -50);
            ImGui::SameLine(0.0f, 0.0f);
            const std::string text = std::to_string(limit) + " MB";
            const ImVec2 at = ImGui::GetCursorScreenPos();
            DrawCentered(ImGui::GetWindowDrawList(), at.x + 55.0f, at.y + ImGui::GetStyle().FramePadding.y, kTeal,
                         text.c_str());
            ImGui::Dummy(ImVec2(110, 1));
            ImGui::SameLine(0.0f, 0.0f);
            step("+", 50);
        });
        const uint64_t used = (downloaded_ + (1 << 20) - 1) >> 20;
        const std::string of = std::to_string(used) + " of " + std::to_string(limit) + " MB";
        Option("Used now", of.c_str(), 392.0f, [&] {
            const ImVec2 at = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + ImGui::GetFrameHeight() * 0.5f - 4.0f));
            mcla::ui::SegmentMeter(float(downloaded_) / float(uint64_t(limit) << 20), 296.0f, 20);
            ImGui::SetCursorScreenPos(ImVec2(at.x + 312.0f, at.y));
            ImGui::BeginDisabled(downloaded_ == 0);
            if (RedButton("Clear", ImVec2(80, 0)))
                worker_.Do([this]() -> Worker::Result {
                    decals::ClearDownloaded();
                    const uint64_t size = decals::DownloadedSize();
                    return [this, size] {
                        downloaded_ = size;
                        Say(size ? "Deleted. The ones on cars around you stay." : "Downloaded decals deleted");
                    };
                });
            ImGui::EndDisabled();
        });
        Option("Let others save mine", "Off: players still see your decals, but cannot save them from the game.", 76.0f,
               [] { OnOff("allow", set::decals_allow_saving.Get(), "decals_allow_saving"); });
        const std::string kinds = std::string(kKinds) + ". New files show up by themselves.";
#ifdef _WIN32
        Option("Decals folder", kinds.c_str(), 140.0f,
               [this] { if (ImGui::Button("Open folder", ImVec2(140, 0))) OpenFolder(); }, true);
#else
        Option("Decals folder", kinds.c_str(), 0.0f, [] {}, true);
#endif
        ImGui::EndChild();
    }

    // The left end of the prompts' bar.
    void DrawFooter() {
        std::string text;
        if (page_ == Page::kMine)
            text = std::to_string(listed_.size()) + " of " + std::to_string(decals::kLibraryCount) + " decals";
        else if (page_ == Page::kRoom)
            text = view_.room.empty()       ? ""
                   : view_.room.size() == 1 ? "1 other player in the room"
                                            : std::to_string(view_.room.size()) + " other players in the room";
        else
            text = "Also in the pause menu: Extras, Decals";
        ImGui::PushFont(nullptr, kNote);
        const ImVec2 low = ImGui::GetWindowPos();
        ImGui::GetWindowDrawList()->AddText(
            ImVec2(low.x + ImGui::GetStyle().WindowPadding.x + 16.0f, low.y + ImGui::GetWindowHeight() - 33.0f),
            IM_COL32(154, 154, 147, 255), text.c_str());
        ImGui::PopFont();
    }

    void DrawToast() {
        if (toast_.empty()) return;
        if (Clock::now() > toast_until_) {
            toast_.clear();
            return;
        }
        // Beside the title, where it covers nothing the player may want to press.
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 low = ImGui::GetWindowPos(), size = ImGui::CalcTextSize(toast_.c_str());
        const ImVec2 b(low.x + ImGui::GetWindowWidth() - 23.0f, low.y + 18.0f + size.y + 14.0f);
        const ImVec2 a(b.x - size.x - 32.0f, low.y + 18.0f);
        draw->AddRectFilled(a, b, IM_COL32(12, 90, 90, 255), 6.0f);
        draw->AddRect(a, b, kTeal, 6.0f);
        draw->AddText(ImVec2(a.x + 16.0f, a.y + 7.0f), IM_COL32_WHITE, toast_.c_str());
    }

    rex::ui::IUISystem* ui_;
    mcla::ui::InputBlock pad_block_;
    Page page_ = Page::kMine;
    bool first_frame_ = false;

    std::vector<Decal> listed_;
    std::set<Hash> have_;
    decals::WindowView view_;
    std::set<uint64_t> friends_;
    std::set<Hash> reported_;
    Hash reporting_{};  // the picture whose Report waits for a yes
    std::map<Hash, std::string> sizes_;
    Clock::time_point next_look_{}, next_slow_look_{};
    uint64_t downloaded_ = 0;
    bool size_asked_ = false;

    uint32_t selected_ = 0;
    size_t selected_at_ = 0;
    uint64_t player_ = 0;
    int ground_ = 0;
    bool asking_ = false, renaming_ = false, focus_name_ = false, to_top_ = false, picking_ = false;
    char name_[128] = {};
    char search_[64] = {};

    std::vector<fs::path> dropped_;
    Clock::time_point dropped_at_{};
    std::string toast_;
    Clock::time_point toast_until_{};

    Pictures pictures_;
    // After everything its jobs touch: it stops first.
    Worker worker_;
    rex::ScopeGuard listening_;
};

}  // namespace

void StartDecalsWindow(rex::ui::IUISystem& ui) {
    if (g_dialog) return;
    ui.AddDialog(std::make_unique<DecalsDialog>(ui));
}

void DecalsWindowOpen() { g_open_asked.store(true); }

bool DecalsCapturesInput() { return g_open.load(std::memory_order_relaxed); }

}  // namespace larecomp

#else  // REXGLUE_HAS_XEO3_TARGET
namespace larecomp {
void StartDecalsWindow(rex::ui::IUISystem&) {}
void DecalsWindowOpen() {}
bool DecalsCapturesInput() { return false; }
}  // namespace larecomp
#endif  // REXGLUE_HAS_XEO3_TARGET

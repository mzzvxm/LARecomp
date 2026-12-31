#include "mod_browser_ui.h"

#include "mc_engine/ui/hub.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <imgui.h>

#include <rex/platform/file.h>
#include <rex/ui/ui_system.h>
#define LARECOMP_MODS_HAS_IMAGES 1

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#endif

#include "larecomp_log.h"
#include "settings/larecomp_settings.h"
#include "mc_engine/modloader/mod_session_setting.h"
#include "../../online/server_browser/browser_client.h"
#include "local_mod_scan_rules.h"
#include "local_mod_switch_rules.h"
#include "local_remote_scan_rules.h"
#include "mod_download.h"
#include "mod_download_publish_rules.h"
#include "mc_engine/core/restart.h"
#include "mc_engine/modloader/modloader.h"
#include "mc_engine/ui/imgui_theme.h"
#include "mc_engine/ui/overlay_support.h"

namespace fs = std::filesystem;

namespace larecomp {
namespace {

namespace br = browser;

std::atomic<bool> g_mod_open{false};
std::atomic<bool> g_mod_open_asked{false};

constexpr const char* kDisabledPrefix = ".disabled_";
constexpr const char* kOldPrefix = ".old_";
constexpr float kThumb = 72.0f;

// The MCLA palette (mc_engine/ui/imgui_theme.h) under this file's names.
constexpr ImVec4 kGold = mcla::ui::kColorYellow;
constexpr ImVec4 kGreen = mcla::ui::kColorGood;
constexpr ImVec4 kAmber = mcla::ui::kColorWarn;
constexpr ImVec4 kRed = mcla::ui::kColorBad;
constexpr ImVec4 kBlue = mcla::ui::kColorCyanGlow;

// A path from UTF-8 text (fs::u8path is deprecated in C++20).
fs::path FromUtf8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

std::string Utf8(const fs::path& p) {
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

// ------------------------------------------------------------- installed ---

using mc::modloader::LocalScanState;
using mc::modloader::LatestModScan;

struct LocalMod {
    std::string name;    // without the prefix
    std::string folder;  // its folder name in models/
    bool enabled = true;
    bool backup = false;  // a .old_ copy the browsers kept
    std::string restore_name;
    mc::modloader::LocalModTotals totals;
    br::ModInfo info;
    std::vector<uint8_t> image;
};

struct LocalScan {
    std::vector<LocalMod> mods;
    LocalScanState state = LocalScanState::kComplete;
    bool restored = false;
};

LocalScan ScanLocal(const fs::path& models_dir) {
    LocalScan out;
    const auto add_mod = [&](const fs::path& dir) {
        LocalMod m;
        try {
            m.folder = Utf8(dir.filename());
        } catch (const std::system_error&) {
            return false;
        }
        const auto& folder = m.folder;
        if (folder.rfind(kDisabledPrefix, 0) == 0) {
            m.name = folder.substr(std::strlen(kDisabledPrefix));
            m.enabled = false;
        } else if (folder.rfind(kOldPrefix, 0) == 0) {
            m.name = folder.substr(std::strlen(kOldPrefix));
            m.backup = true;
            m.enabled = false;
            const auto name = br::download::NumberedModName(folder, kOldPrefix);
            if (!name.empty()) {
                const auto final = models_dir / FromUtf8(std::string(name));
                std::error_code ec;
                if (fs::is_directory(fs::symlink_status(br::download::ModSibling(final, ".restore_") / dir.filename(), ec))) {
                    m.restore_name = name;
                }
            }
        } else if (mc::modloader::IsReservedModFolder(folder)) {
            return true;  // .cache, a download in progress, the texture dumps, ...
        } else {
            m.name = folder;
        }
        try {
            m.totals = mc::modloader::ReadLocalModTotals(dir);
            if (m.totals.missing) return false;
            m.info = br::ReadLocalModInfo(dir);
            m.image = br::ReadLocalModImage(dir, m.info);
        } catch (const std::system_error&) {
            // Keep the card when a metadata read or path conversion fails.
            m.totals.partial = true;
        }
        const bool complete = !m.totals.partial;
        out.mods.push_back(std::move(m));
        return complete;
    };
    try {
        out.state = mc::modloader::VisitInstalledModDirectories(models_dir, add_mod, out.restored);
    } catch (const fs::filesystem_error&) {
        out.state = out.mods.empty() ? LocalScanState::kInaccessible : LocalScanState::kPartial;
    }
    std::sort(out.mods.begin(), out.mods.end(), [](const LocalMod& a, const LocalMod& b) {
        if (a.backup != b.backup) return !a.backup;
        return a.name < b.name;
    });
    return out;
}

// ------------------------------------------------------------- available ---

struct Offer {
    std::string server;  // its name or address
    std::string host;
    uint16_t http_port = 0;
    bool required = false;
    br::ServerMod mod;
};

struct Available {
    std::string name;
    std::vector<Offer> offers;  // the highest version first
};

// Every server that answered and has mods: its manifest (with each mod's
// mod.toml and image), compared with here.
std::vector<Available> ScanServers(const br::Snapshot& snap, const fs::path& models_dir) {
    std::vector<const br::ServerView*> servers;
    for (const auto& s : snap.servers)
        if (s.answered && s.http_port && (s.mods_required + s.mods_optional) > 0) servers.push_back(&s);
    std::vector<br::ModCheck> checks(servers.size());
    std::atomic<size_t> next{0};
    mc::modloader::RunModScanChildren(std::min<size_t>(6, servers.size()), [&] {
        for (size_t k; (k = next.fetch_add(1)) < servers.size();)
            checks[k] = br::CheckServerMods(servers[k]->host, servers[k]->http_port, true, true, models_dir);
    });

    std::map<std::string, Available> by_name;
    for (size_t k = 0; k < servers.size(); ++k) {
        if (!checks[k].ok) continue;
        for (auto& m : checks[k].mods) {
            Available& a = by_name[m.name];
            a.name = m.name;
            Offer o;
            o.server = servers[k]->name.empty() ? servers[k]->address : servers[k]->name;
            o.host = servers[k]->host;
            o.http_port = servers[k]->http_port;
            o.required = m.required;
            o.mod = std::move(m);
            a.offers.push_back(std::move(o));
        }
    }
    std::vector<Available> out;
    for (auto& [name, a] : by_name) {
        std::stable_sort(a.offers.begin(), a.offers.end(), [](const Offer& x, const Offer& y) {
            return br::CompareVersions(x.mod.info.version, y.mod.info.version) > 0;
        });
        out.push_back(std::move(a));
    }
    return out;
}

// What a server's copy of a mod means for the one here.
enum class Verdict { kSame, kUpdate, kDifferent, kOlderThere, kMissing };

Verdict Judge(const LocalMod* local, const br::ServerMod& remote) {
    if (!local || !local->enabled) return Verdict::kMissing;
    if (remote.state == br::ModState::kInstalled) return Verdict::kSame;
    const std::string& lv = local->info.version;
    const std::string& rv = remote.info.version;
    if (!lv.empty() && !rv.empty()) {
        const int c = br::CompareVersions(rv, lv);
        if (c > 0) return Verdict::kUpdate;
        if (c < 0) return Verdict::kOlderThere;
    }
    // No versions to go by (or the same number with other files).
    return Verdict::kDifferent;
}

// ---------------------------------------------------------------- window ---

class ModBrowserDialog;
ModBrowserDialog* g_mod_dialog = nullptr;

class ModBrowserDialog final : public mcla::ui::PanelDialog {
public:
    explicit ModBrowserDialog(rex::ui::IUISystem& ui) : ui_(&ui) {
        g_mod_dialog = this;
        hub::Register(hub::kMods, {[] { if (g_mod_dialog) g_mod_dialog->Open_(); },
                                   [] { if (g_mod_dialog) g_mod_dialog->Close_(); },
                                   [] { return g_mod_open.load(); }});
    }
    ~ModBrowserDialog() override {
        g_mod_dialog = nullptr;
        g_mod_open.store(false);
        pad_block_.Set(false);
    }

    void Toggle() {
        if (g_mod_open.load())
            Close_();
        else
            hub::Show(hub::kMods);
    }

protected:
    void OnDraw(ImGuiIO& io) override {
        if (g_mod_open_asked.exchange(false) && !g_mod_open.load()) hub::Show(hub::kMods);
        if (!g_mod_open.load()) return;

        bool b_pressed = false;
        const bool pad = FeedBrowserGamepad(io, &b_pressed);
        if (pad) io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard;
        TakeResults();

        hub::PlaceWindow(io);
        // The word follows the device the player used last (B, CIRCLE or ESC), not whether a pad is plugged in.
        const mcla::ui::Prompt prompts[] = {{"CLOSE", mcla::ui::CloseKeyLabel("mod browser"), mcla::ui::kPromptBack}};
        // Dense screen: rows a step smaller, like the game's mission lists.
        ImGui::PushFont(nullptr, mcla::ui::kSmallSize);
        if (mcla::ui::BeginPanel(hub::kWindowId, hub::kTitle, mcla::ui::PanelIcon::kInfo,
                                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
                                     ImGuiWindowFlags_NoScrollWithMouse,
                                 prompts)) {
            if (first_frame_) {
                ImGui::SetWindowFocus();
                first_frame_ = false;
            }
            hub::TabStrip(hub::kMods);
            DrawToolbar();
            const int updates = CountUpdates();
            const std::string installed_tab =
                updates ? "Installed (" + std::to_string(updates) + " update" + (updates > 1 ? "s" : "") + ")###inst"
                        : std::string("Installed###inst");
            if (ImGui::BeginTabBar("##tabs")) {
                if (ImGui::BeginTabItem(installed_tab.c_str())) {
                    DrawInstalled();
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Available on servers###avail")) {
                    DrawAvailable();
                    ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }
        }
        const bool close_clicked = mcla::ui::EndPanel() == 0;
        ImGui::PopFont();

        const bool typing = ImGui::GetIO().WantTextInput;
        if (hub::CloseKeyPressed() || close_clicked ||
            ((b_pressed || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) && !typing))
            Close_();
        else
            hub::Apply();
    }

private:
    void Open_() {
        // CHECK: Trace the executable lookup in game across open, refresh and reopen.
        models_dir_ = mc::modloader::ModRootDir(rex::platform::GetExecutableFolder());
        models_dir_name_ = Utf8(models_dir_.filename());
        g_mod_open.store(true);
        pad_block_.Set(true);
        first_frame_ = true;
        client_.SetAutoRefresh(true);
        Rescan();
        LARECOMP_APP_INFO("[mods] browser opened");
    }

    void Close_() {
        g_mod_open.store(false);
        local_scan_.Discard();
        remote_scan_.Discard();
        remote_wait_since_.reset();
        pad_block_.Set(false);
        client_.SetAutoRefresh(false);
        auto& io = ui_->GetImGuiIO();
        io.ConfigFlags &= ~(ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard);
        io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
        ReleaseBrowserGamepad();
    }

    // Every refresh replaces the server comparison against the previous local files.
    void Rescan() {
        mc::modloader::RequestModBrowserScans(local_scan_, [models_dir = models_dir_, notice = restored_during_scan_] {
            auto result = ScanLocal(models_dir);
            if (result.restored) notice->store(true);
            return result;
        }, remote_scan_, remote_wait_since_);
        remote_failed_ = false;
    }

    bool ScanningRemote() const { return remote_wait_since_.has_value() || remote_scan_.Scanning(); }

    void TakeResults() {
        // A superseded scan can still have restored files the loader needs to pick up on restart.
        needs_restart_ |= restored_during_scan_->exchange(false);
        if (auto done = local_scan_.Poll()) {
            auto result = std::move(done->result).value_or(LocalScan{{}, LocalScanState::kInaccessible});
            local_ = std::move(result.mods);
            local_state_ = result.state;
            const char* status = "complete";
            if (local_state_ == LocalScanState::kPartial) status = "partial";
            if (local_state_ == LocalScanState::kInaccessible) status = "inaccessible";
            LARECOMP_APP_INFO("[mods] local scan {} in {}/ ({} mods)", status, models_dir_name_, local_.size());
            for (const auto& m : local_) MakeTexture("local:" + m.folder, m.image);
        }
        // The servers' manifests once their list is in (or after 4 s anyway).
        if (remote_wait_since_) {
            auto snap = client_.Take();
            if ((!snap.refreshing && snap.generation > 1) ||
                std::chrono::steady_clock::now() - *remote_wait_since_ > std::chrono::seconds(4)) {
                remote_scan_.Request([snap = std::move(snap), models_dir = models_dir_] {
                    return ScanServers(snap, models_dir);
                });
                remote_wait_since_.reset();
            }
        }
        if (auto done = remote_scan_.Poll()) {
            remote_failed_ = !done->result;
            if (done->result) {
                remote_ = std::move(*done->result);
                for (const auto& a : remote_)
                    for (const auto& o : a.offers) MakeTexture("remote:" + a.name + "@" + o.server, o.mod.image);
            }
        }
    }

    void MakeTexture(const std::string& key, const std::vector<uint8_t>& bytes) {
#if defined(LARECOMP_MODS_HAS_IMAGES)
        // In OnDraw's call tree (TakeResults): the ImGui context is current, which IconTexture needs.
        if (bytes.empty() || textures_.count(key) || refused_.count(key)) return;
        auto tex = mcla::ui::IconTexture::FromEncoded(bytes.data(), bytes.size());
        if (tex) {
            textures_[key] = std::move(tex);
        } else if (refused_.insert(key).second) {
            LARECOMP_APP_WARN("[mods] the picture of {} could not be decoded", key);
        }
#else
        (void)key;
        (void)bytes;
#endif
    }

    // The mod's picture, or a grey square with its initial.
    void Thumb(const std::string& key, const std::string& name) {
        auto it = textures_.find(key);
        if (it != textures_.end()) {
            ImGui::Image(it->second->Ref(), ImVec2(kThumb, kThumb));
            return;
        }
        const ImVec2 p = ImGui::GetCursorScreenPos();
        auto* dl = ImGui::GetWindowDrawList();
        // Dark glass with the frosted rim, the initial in the title face.
        dl->AddRectFilled(p, ImVec2(p.x + kThumb, p.y + kThumb), IM_COL32(18, 18, 18, 255), 6.0f);
        dl->AddRect(p, ImVec2(p.x + kThumb, p.y + kThumb), IM_COL32(214, 214, 207, 90), 6.0f, 0, 1.5f);
        const char initial[2] = {name.empty() ? '?' : char(std::toupper(static_cast<unsigned char>(name[0]))), 0};
        ImGui::PushFont(mcla::ui::GetFonts().title, 34.0f);
        const ImVec2 ts = ImGui::CalcTextSize(initial);
        dl->AddText(ImVec2(p.x + (kThumb - ts.x) * 0.5f, p.y + (kThumb - ts.y) * 0.5f),
                    ImGui::GetColorU32(mcla::ui::kColorYellow), initial);
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(kThumb, kThumb));
    }

    // Title, version, author, description: the middle of a card.
    static void Describe(const std::string& name, const br::ModInfo& info, const char* extra = nullptr) {
        ImGui::TextColored(kGold, "%s", info.title.empty() ? name.c_str() : info.title.c_str());
        if (!info.version.empty()) {
            ImGui::SameLine();
            ImGui::TextDisabled("v%s", info.version.c_str());
        }
        if (!info.author.empty()) {
            ImGui::SameLine();
            ImGui::TextDisabled("by %s", info.author.c_str());
        }
        if (!info.title.empty() && info.title != name) ImGui::TextDisabled("%s", name.c_str());
        if (!info.description.empty()) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
            ImGui::TextWrapped("%s", info.description.c_str());
            ImGui::PopTextWrapPos();
        }
        if (extra) ImGui::TextDisabled("%s", extra);
    }

    const Available* RemoteFor(const std::string& name) const {
        for (const auto& a : remote_)
            if (a.name == name) return &a;
        return nullptr;
    }

    const LocalMod* LocalFor(const std::string& name) const {
        for (const auto& m : local_)
            if (!m.backup && m.name == name) return &m;
        return nullptr;
    }

    int CountUpdates() const {
        int n = 0;
        for (const auto& m : local_) {
            if (m.backup || !m.enabled) continue;
            if (const Available* a = RemoteFor(m.name))
                if (Judge(&m, a->offers.front().mod) == Verdict::kUpdate) ++n;
        }
        return n;
    }

    void StartDownload(const std::string& name, const Offer& o) {
        LARECOMP_APP_INFO("[mods] downloading {} {} ({}) from {}", name, o.mod.info.version,
                          br::FormatBytes(o.mod.need_bytes), o.server);
        download_name_ = name;
        download_ = std::make_unique<br::ModDownload>(o.host, o.http_port, std::vector<br::ServerMod>{o.mod}, models_dir_);
        message_.clear();
    }

    void DrawToolbar() {
        ImGui::SetNextItemWidth(240.0f);
        ImGui::InputTextWithHint("##search", "Search mods...", search_, sizeof(search_));
        ImGui::SameLine();
        if (ImGui::Button(local_scan_.Scanning() || ScanningRemote() ? "Scanning...###refresh" : "Refresh###refresh")) {
            client_.Refresh();
            Rescan();
        }
        if (download_) {
            const auto p = download_->Get();
            ImGui::SameLine();
            const float frac = p.total ? float(double(p.done) / double(p.total)) : 1.0f;
            const std::string label = download_name_ + "  " + br::FormatBytes(p.done) + " / " + br::FormatBytes(p.total) +
                                      (p.waiting && !p.finished ? "  (server busy)" : "") +
                                      (p.retrying && !p.finished ? "  (connection lost, trying again)" : "");
            ImGui::ProgressBar(frac, ImVec2(320, 0), label.c_str());
            if (p.finished) {
                if (p.failed) {
                    message_ = "Download of " + download_name_ + " failed: " + p.error;
                } else {
                    message_ = download_name_ + " installed.";
                    needs_restart_ = true;
                }
                download_.reset();
                textures_.erase("local:" + download_name_);
                Rescan();
            } else {
                ImGui::SameLine();
                if (ImGui::SmallButton("Cancel")) download_->Cancel();
            }
        }
        if (needs_restart_) {
            ImGui::TextColored(kAmber, "Mods changed: they load on the next start.");
            ImGui::SameLine();
            if (ImGui::Button("Restart now")) {
                mcla::RequestGameRestart(*ui_, [this] {
                    if (g_mod_dialog == this)
                        message_ = "Could not restart: close and open the game yourself.";
                });
            }
        }
        if (!message_.empty()) ImGui::TextDisabled("%s", message_.c_str());
        ImGui::Separator();
    }

    bool Matches(const std::string& name, const br::ModInfo& info) const {
        if (!search_[0]) return true;
        auto lower = [](std::string s) {
            for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
            return s;
        };
        const std::string needle = lower(search_);
        for (const std::string* field : {&name, &info.title, &info.author, &info.description})
            if (lower(*field).find(needle) != std::string::npos) return true;
        return false;
    }

    // Room for the button row under the cards and for the panel's footer bar.
    bool BeginCards(const char* id) {
        return ImGui::BeginTable(id, 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY,
                                 ImVec2(0, ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() -
                                               mcla::ui::PanelBottomReserve()));
    }

    void SetupCards() {
        ImGui::TableSetupColumn("##img", ImGuiTableColumnFlags_WidthFixed, kThumb + 4);
        ImGui::TableSetupColumn("##info", ImGuiTableColumnFlags_WidthStretch);
        // Wide enough for "Update: v1.2.3 -> v1.3.0" and the longest button.
        ImGui::TableSetupColumn("##act", ImGuiTableColumnFlags_WidthFixed,
                                std::max(ImGui::CalcTextSize("Update: v00.00.00 -> v00.00.00").x,
                                         ImGui::GetContentRegionAvail().x * 0.26f));
    }

    void DrawInstalled() {
        if (local_scan_.Scanning()) {
            ImGui::TextDisabled("Reading %s/...", models_dir_name_.c_str());
            if (local_.empty()) return;
        } else if (local_state_ == LocalScanState::kInaccessible) {
            ImGui::TextColored(kAmber, "Could not read %s/.", models_dir_name_.c_str());
        } else if (local_state_ == LocalScanState::kPartial) {
            ImGui::TextColored(kAmber, "Some mod folders or files could not be read.");
        } else if (local_.empty()) {
            ImGui::TextDisabled("No mods in %s/.", models_dir_name_.c_str());
        }
        if (BeginCards("##local")) {
            SetupCards();
            for (const auto& m : local_) {
                if (!Matches(m.name, m.info)) continue;
                ImGui::PushID(m.folder.c_str());
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                Thumb("local:" + m.folder, m.info.title.empty() ? m.name : m.info.title);
                ImGui::TableNextColumn();
                std::string size = br::FormatBytes(m.totals.bytes) + ", " + std::to_string(m.totals.files) + " files";
                if (m.totals.partial) size += " (partial scan)";
                Describe(m.name, m.info, size.c_str());

                ImGui::TableNextColumn();
                if (m.backup) {
                    ImGui::TextDisabled("old copy");
                    if (!m.restore_name.empty()) {
                        if (ImGui::SmallButton("Restore")) {
                            message_ = br::download::RestoreSelectedMod(models_dir_ / FromUtf8(m.restore_name),
                                                                        FromUtf8(m.folder));
                            if (message_.empty()) {
                                message_ = m.restore_name + " restored.";
                                needs_restart_ = true;
                            }
                            Rescan();
                        }
                        ImGui::SameLine();
                    }
                    if (ImGui::SmallButton("Delete")) Delete(m);
                } else {
                    if (m.enabled)
                        ImGui::TextColored(kGreen, "on");
                    else
                        ImGui::TextColored(kRed, "off");
                    if (ImGui::SmallButton(m.enabled ? "Turn off" : "Turn on")) SwitchMod(m);
                    // Is there a newer one on a server?
                    if (const Available* a = m.enabled ? RemoteFor(m.name) : nullptr) {
                        const Offer& o = a->offers.front();
                        switch (Judge(&m, o.mod)) {
                        case Verdict::kUpdate:
                            ImGui::TextColored(kBlue, "Update: v%s -> v%s", m.info.version.c_str(),
                                               o.mod.info.version.c_str());
                            ImGui::TextDisabled("from %s", o.server.c_str());
                            ImGui::BeginDisabled(download_ != nullptr);
                            if (ImGui::SmallButton("Update")) StartDownload(m.name, o);
                            ImGui::EndDisabled();
                            break;
                        case Verdict::kDifferent:
                            ImGui::TextColored(kAmber, "differs from %s", o.server.c_str());
                            ImGui::BeginDisabled(download_ != nullptr);
                            if (ImGui::SmallButton("Get the server's copy")) StartDownload(m.name, o);
                            ImGui::EndDisabled();
                            break;
                        case Verdict::kOlderThere:
                            ImGui::TextDisabled("newer than %s's", o.server.c_str());
                            break;
                        default:
                            ImGui::TextDisabled("same as %s", o.server.c_str());
                            break;
                        }
                    }
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        const std::string open = "Open the " + models_dir_name_ + " folder";
        if (ImGui::Button(open.c_str())) OpenFolder();
    }

    void DrawAvailable() {
        if (ScanningRemote() && remote_.empty()) {
            ImGui::TextDisabled("Asking the servers for their mods...");
            return;
        }
        if (remote_failed_) {
            ImGui::TextColored(kAmber, "Could not scan servers for mods.");
            if (remote_.empty()) return;
        }
        if (remote_.empty()) {
            ImGui::TextDisabled("No server offers mods right now (or none answered).");
            ImGui::TextDisabled("Servers come from online_master_server and server_browser_servers.");
            return;
        }
        if (BeginCards("##remote")) {
            SetupCards();
            for (const auto& a : remote_) {
                const Offer& o = a.offers.front();  // the newest
                if (!Matches(a.name, o.mod.info)) continue;
                ImGui::PushID(a.name.c_str());
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                Thumb("remote:" + a.name + "@" + o.server, o.mod.info.title.empty() ? a.name : o.mod.info.title);
                ImGui::TableNextColumn();
                std::string where = br::FormatBytes(o.mod.bytes) + "  -  on ";
                for (size_t i = 0; i < a.offers.size(); ++i)
                    where += (i ? ", " : "") + a.offers[i].server + (a.offers[i].required ? " (required)" : "");
                Describe(a.name, o.mod.info, where.c_str());

                ImGui::TableNextColumn();
                const LocalMod* local = LocalFor(a.name);
                const Verdict v = Judge(local, o.mod);
                ImGui::BeginDisabled(download_ != nullptr);
                switch (v) {
                case Verdict::kSame:
                    ImGui::TextColored(kGreen, "installed");
                    break;
                case Verdict::kUpdate:
                    ImGui::TextColored(kBlue, "update: v%s -> v%s", local->info.version.c_str(),
                                       o.mod.info.version.c_str());
                    if (ImGui::Button("Update")) StartDownload(a.name, o);
                    break;
                case Verdict::kDifferent:
                    ImGui::TextColored(kAmber, "you have another copy");
                    if (ImGui::Button("Replace with this one")) StartDownload(a.name, o);
                    break;
                case Verdict::kOlderThere:
                    ImGui::TextDisabled("yours is newer (v%s)", local->info.version.c_str());
                    break;
                case Verdict::kMissing:
                    if (local && !local->enabled) ImGui::TextDisabled("yours is turned off");
                    if (ImGui::Button(("Install  " + br::FormatBytes(o.mod.need_bytes)).c_str()))
                        StartDownload(a.name, o);
                    break;
                }
                ImGui::EndDisabled();
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
    }

    void SwitchMod(const LocalMod& m) {
        const fs::path from = models_dir_ / FromUtf8(m.folder);
        const fs::path to = models_dir_ / FromUtf8(m.enabled ? std::string(kDisabledPrefix) + m.name : m.name);
        const auto move = mc::modloader::SwitchLocalMod(from, to);
        using enum mc::modloader::LocalModMoveState;
        switch (move.state) {
        case kOccupied:
            message_ = "Cannot: " + models_dir_name_ + "/" + Utf8(to.filename()) + " already exists.";
            return;
        case kInaccessible:
            message_ = "Cannot access or change the mod folders (" + move.error.message() + ").";
            return;
        case kUnsupported:
            message_ = "Safe rename is unavailable for " + m.folder + " (" + move.error.message() + ").";
            return;
        case kFailed:
            message_ = "Cannot rename " + m.folder + " (" + move.error.message() + ").";
            return;
        case kMoved:
            break;
        }
        LARECOMP_APP_INFO("[mods] {} turned {}", m.name, m.enabled ? "off" : "on");
        message_ = m.name + (m.enabled ? " turned off." : " turned on.");
        needs_restart_ = true;
        textures_.erase("local:" + m.folder);
        Rescan();
    }

    void Delete(const LocalMod& m) {
        const auto ec = br::download::DeleteModBackup(models_dir_ / FromUtf8(m.folder));
        message_ = ec ? "Cannot delete " + m.folder + " (" + ec.message() + ")" : "Deleted " + m.folder + ".";
        textures_.erase("local:" + m.folder);
        Rescan();
    }

    void OpenFolder() {
#ifdef _WIN32
        ShellExecuteW(nullptr, L"open", models_dir_.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#endif
    }

    rex::ui::IUISystem* ui_;
    mcla::ui::InputBlock pad_block_;
    br::Client client_;
    fs::path models_dir_;
    std::string models_dir_name_;
    LatestModScan<LocalScan> local_scan_;
    std::shared_ptr<std::atomic<bool>> restored_during_scan_ = std::make_shared<std::atomic<bool>>(false);
    LatestModScan<std::vector<Available>> remote_scan_;
    std::optional<std::chrono::steady_clock::time_point> remote_wait_since_;
    bool remote_failed_ = false;
    LocalScanState local_state_ = LocalScanState::kComplete;
    std::vector<LocalMod> local_;
    std::vector<Available> remote_;
    std::map<std::string, std::unique_ptr<mcla::ui::IconTexture>> textures_;
    std::set<std::string> refused_;  // pictures that did not decode, so each is tried and logged once
    std::unique_ptr<br::ModDownload> download_;
    std::string download_name_;
    std::string message_;
    bool needs_restart_ = false;
    bool first_frame_ = false;
    char search_[64] = {};
};

}  // namespace

void StartModBrowser(rex::ui::IUISystem& ui) {
    if (!larecomp::mods::Enabled(larecomp::mods::Route::kBrowser,
                                  larecomp::mods::WithoutMods())) return;
    if (g_mod_dialog) return;
    // The dialog is always in the UI system's list and draws nothing while closed (as it did on 0.10); the UI
    // system owns it, and its destructor clears g_mod_dialog.
    ui.AddDialog(std::make_unique<ModBrowserDialog>(ui));
}

void ModBrowserKeyPressed() {
    if (g_mod_dialog) g_mod_dialog->Toggle();
}

void ModBrowserOpen() { g_mod_open_asked.store(true); }

bool ModBrowserCapturesInput() { return g_mod_open.load(std::memory_order_relaxed); }

}  // namespace larecomp

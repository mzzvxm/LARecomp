#include "identity_ui.h"

#include "../friends/friends_ui.h"
#include "mc_engine/ui/hub.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <imgui.h>

#include "settings/larecomp_settings.h"
#include <rex/platform/file.h>
#include <rex/ui/ui_system.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commdlg.h>
#include <objbase.h>
#include <shellapi.h>
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "ole32.lib")
#endif

#include "larecomp_log.h"
#include "profile/larecomp_profile_store.h"
#include "../../modloader/modsbrowser/mod_browser_ui.h"
#include "../local_date.h"
#include "../server_browser/browser_join.h"
#include "backup_picker.h"
#include "identity_client.h"
#include "identity_rename.h"
#include "identity_store.h"
#include "site_link.h"
#include "mc_engine/core/restart.h"
#include "mc_engine/ui/imgui_theme.h"
#include "mc_engine/ui/overlay_support.h"

namespace larecomp {

namespace {

namespace id = larecomp::identity;

std::atomic<bool> g_open{false};
std::atomic<bool> g_pause_screen{false};

// Empty when the server sent a time that cannot be shown.
std::string When(int64_t unix_time) { return larecomp::online::LocalDate(unix_time, "%Y-%m-%d %H:%M"); }

void CopyToClipboard(const std::string& text) {
#ifdef _WIN32
    if (!OpenClipboard(nullptr)) return;
    EmptyClipboard();
    if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, text.size() + 1)) {
        std::memcpy(GlobalLock(mem), text.c_str(), text.size() + 1);
        GlobalUnlock(mem);
        SetClipboardData(CF_TEXT, mem);
    }
    CloseClipboard();
#else
    ImGui::SetClipboardText(text.c_str());
#endif
}

// ImGui text is UTF-8; std::filesystem::path(std::string) on Windows reads the
// ANSI code page, so paths go through these.
std::string PathToUtf8(const std::filesystem::path& p) {
#ifdef _WIN32
    const std::wstring w = p.wstring();
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size_t(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), out.data(), n, nullptr, nullptr);
    return out;
#else
    return p.string();
#endif
}

std::filesystem::path Utf8ToPath(const std::string& s) {
#ifdef _WIN32
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), n);
    return std::filesystem::path(w);
#else
    return std::filesystem::path(s);
#endif
}

#ifdef _WIN32
// The Windows file dialog, picking an existing backup or naming a new one.
// Blocking: called off the UI thread. Empty when cancelled.
std::string PickBackupFile(const std::string& start) {
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const std::filesystem::path start_path = Utf8ToPath(start);
    wchar_t file[MAX_PATH] = {};
    const std::wstring name = start_path.filename().wstring();
    std::wcsncpy(file, name.c_str(), MAX_PATH - 1);
    const std::wstring dir = start_path.parent_path().wstring();
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetForegroundWindow();
    ofn.lpstrFilter = L"LARecomp identity backup (*.lrid)\0*.lrid\0All files (*.*)\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrInitialDir = dir.empty() ? nullptr : dir.c_str();
    ofn.lpstrDefExt = L"lrid";
    ofn.lpstrTitle = L"Identity backup file";
    // A save dialog without the overwrite prompt: it names a new file for
    // Export and picks an existing one for Import.
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    const bool ok = GetSaveFileNameW(&ofn) != 0;
    if (SUCCEEDED(co)) CoUninitialize();
    return ok ? PathToUtf8(std::filesystem::path(file)) : std::string();
}
#endif

// The MCLA palette (mc_engine/ui/imgui_theme.h) under this file's names.
constexpr ImVec4 kGood = mcla::ui::kColorGood;
constexpr ImVec4 kWarn = mcla::ui::kColorWarn;
constexpr ImVec4 kBad = mcla::ui::kColorBad;
constexpr ImVec4 kDim = mcla::ui::kColorTextDim;

class IdentityDialog;
IdentityDialog* g_dialog = nullptr;

class IdentityDialog final : public mcla::ui::PanelDialog {
public:
    explicit IdentityDialog(rex::ui::IUISystem& ui) : ui_(&ui) {
        g_dialog = this;
        hub::Register(hub::kProfile, {[] { if (g_dialog) g_dialog->Open_(Page::kManage); },
                                      [] { if (g_dialog) g_dialog->Close_(); },
                                      [] { return g_open.load(); }});
    }
    ~IdentityDialog() override {
        g_dialog = nullptr;
        pad_block_.Set(false);
    }

    void Toggle() {
        if (g_open.load())
            Close_();
        else
            hub::Show(hub::kProfile);
    }

protected:
    void OnDraw(ImGuiIO& io) override {
        status_ = id::GetStatus();
        code_ = id::PendingRecoveryCode();
        // Also while the window is up: the last page of the setup needs the answer.
        if (status_.check == id::Check::kVerified) id::AskSiteLinked(kAskLinkedGap);
        AutoOpen();
        if (!g_open.load()) return;

        bool b_pressed = false;
        const bool pad = FeedBrowserGamepad(io, &b_pressed);
        if (pad) io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard;

        hub::PlaceWindow(io);
        // The word follows the device the player used last (B, CIRCLE or ESC), not whether a pad is plugged in.
        const bool sub_page = !IsRoot(page_);
        const mcla::ui::Prompt prompts[] = {
            {sub_page ? "BACK" : "CLOSE", mcla::ui::CloseKeyLabel("identity window"), mcla::ui::kPromptBack}};
        ImGui::PushFont(nullptr, kTextSize);
        const bool panel = mcla::ui::BeginPanel(hub::kWindowId, hub::kTitle, mcla::ui::PanelIcon::kInfo,
                                                ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
                                                    ImGuiWindowFlags_NoScrollWithMouse,
                                                prompts);
        // The page scrolls inside the body; the footer bar stays put. EndChild
        // pairs with every BeginChild, whatever it returns.
        if (panel) hub::TabStrip(hub::kProfile);
        const float body_h = panel ? ImGui::GetContentRegionAvail().y - mcla::ui::PanelBottomReserve() : 0.0f;
        const float width = page_ == Page::kManage ? 1060.0f : 540.0f;
        const bool body = panel && hub::BeginColumn("##identity_body", width, body_h);
        if (body) {
            if (first_frame_) {
                ImGui::SetWindowFocus();
                first_frame_ = false;
            }
            DrawPage();
        }
        if (panel) ImGui::EndChild();
        const bool close_clicked = mcla::ui::EndPanel() == 0;
        ImGui::PopFont();

        const bool typing = ImGui::GetIO().WantTextInput;
        if (hub::CloseKeyPressed()) {
            Close_();
        } else if (close_clicked || ((b_pressed || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) && !typing)) {
            if (sub_page)
                Go(Parent());
            else
                Close_();
        } else {
            hub::Apply();
        }
    }

private:
    // The setup is kName > kCode > kDone, with kTaken in place of kName when
    // the nick belongs to someone else. kManage is what the My profile tab shows.
    enum class Page { kName, kTaken, kCode, kDone, kManage, kRecover, kChange, kBackup, kKeptCode, kSite, kSiteRecover, kInvite };
    enum class RestartPage { kNone, kImportedBackup, kChangedNick };

    void DrawRestartButton(const char* label, RestartPage page) {
        if (ImGui::Button(label)) {
            restart_failed_ = RestartPage::kNone;
            mcla::RequestGameRestart(*ui_, [this, page] {
                if (g_dialog == this) restart_failed_ = page;
            });
        }
        if (restart_failed_ == page)
            ImGui::TextColored(kBad, "Could not restart. Close and reopen the game.");
    }

    // Opens once for each thing that needs the player: a code to write down,
    // someone claiming the nick, the nick being taken. Never over a join under
    // way; it waits for it to end. The invitation to link the name is not urgent:
    // it waits for the pause menu.
    void AutoOpen() {
        if (hub::OpenTab() >= 0) return;
        const browser::JoinPhase join = browser::GetJoinStatus().phase;
        if (join != browser::JoinPhase::kIdle && join != browser::JoinPhase::kFailed) return;
        std::string reason;
        Page page = Page::kManage;
        if (!code_.empty() && code_ != shown_code_ && CodeReminderDue()) {
            shown_code_ = code_;
            reason = "code";
            page = Page::kName;
        } else if (status_.incoming_until && status_.incoming_until != shown_incoming_) {
            shown_incoming_ = status_.incoming_until;
            reason = "incoming";
        } else if (status_.check == id::Check::kTaken && !shown_taken_) {
            shown_taken_ = true;
            reason = "taken";
            page = Page::kTaken;
        } else if (status_.check == id::Check::kVerified && g_pause_screen.load(std::memory_order_relaxed) && InviteDue()) {
            PutInviteOff();
            reason = "link";
            page = Page::kInvite;
        }
        if (status_.check != id::Check::kTaken) shown_taken_ = false;
        if (!reason.empty()) {
            LARECOMP_APP_INFO("[identity] window opened ({})", reason);
            Open_(page);
        }
    }

    // The player can put the code's window off for 30 days or for good; the
    // My profile tab still shows it.
    static bool CodeReminderDue() {
        const int64_t after = id::RecoveryCodeRemindAfter();
        if (after == id::kNeverRemind) return false;
        return after == 0 || int64_t(std::time(nullptr)) >= after;
    }

    // The website says the name is not linked, and the last invitation is old enough.
    static bool InviteDue() {
        if (id::GetSiteLinked() != id::SiteLinked::kNo || !id::KeyStored() || id::SiteName().empty()) return false;
        const int64_t after = id::SiteLinkRemindAfter();
        return after != id::kNeverRemind && int64_t(std::time(nullptr)) >= after;
    }

    static void PutInviteOff() {
        if (id::SiteLinkRemindAfter() != id::kNeverRemind)
            id::SetSiteLinkRemindAfter(int64_t(std::time(nullptr)) + 30 * 24 * 60 * 60);
    }

    static bool IsRoot(Page p) {
        return p == Page::kName || p == Page::kTaken || p == Page::kDone || p == Page::kManage || p == Page::kInvite;
    }

    void Go(Page p) {
        if (IsRoot(p)) root_ = p;
        page_ = p;
        focus_primary_ = true;
    }

    // Where BACK leads from a page that is not a root.
    Page Parent() const { return page_ == Page::kCode ? Page::kName : root_; }

    void DrawPage() {
        if (!id::Loaded()) {
            ImGui::TextColored(kBad, "No online identity (no profile).");
            return;
        }
        // The nick turned out to be someone else's while the setup was up.
        if (page_ == Page::kName && status_.check == id::Check::kTaken) Go(Page::kTaken);
        if (id::RestartNeeded()) {
            ImGui::TextColored(kWarn, "A backup was imported: restart the game to use it.");
            DrawRestartButton("Restart now##imported_backup", RestartPage::kImportedBackup);
            ImGui::Separator();
        } else if (!id::KeyStored()) {
            ImGui::TextWrapped("Your key is temporary, so close other copies of the game, check folder permissions "
                               "and restart before claiming or recovering a name.");
        } else if (id::Unsaved()) {
            ImGui::TextWrapped("Your key file could not be written yet. Write your recovery code down, close other "
                               "copies of the game and leave this one open. It keeps trying.");
        }
        switch (page_) {
            case Page::kName: DrawName(); break;
            case Page::kTaken: DrawTaken(); break;
            case Page::kCode: DrawCode(); break;
            case Page::kDone: DrawDone(); break;
            case Page::kManage: DrawManage(); break;
            case Page::kRecover: DrawRecover(); break;
            case Page::kChange: DrawChange(); break;
            case Page::kBackup: DrawBackup(); break;
            case Page::kKeptCode: DrawKeptCode(); break;
            case Page::kSite: DrawSite(); break;
            case Page::kSiteRecover: DrawSiteRecover(); break;
            case Page::kInvite: DrawInvite(); break;
        }
    }

    static void Heading(const char* text) {
        ImGui::PushStyleColor(ImGuiCol_Text, mcla::ui::kColorYellow);
        ImGui::PushFont(nullptr, kTextSize * 1.15f);
        ImGui::TextWrapped("%s", text);
        ImGui::PopFont();
        ImGui::PopStyleColor();
    }

    static void Note(const char* text) {
        ImGui::PushStyleColor(ImGuiCol_Text, kDim);
        ImGui::TextWrapped("%s", text);
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }

    // Three bars, the first `done` lit.
    static void Steps(int done) {
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        for (int i = 0; i < 3; ++i) {
            const float x = at.x + float(i) * 40.0f;
            draw->AddRectFilled(ImVec2(x, at.y), ImVec2(x + 32.0f, at.y + 4.0f),
                                ImGui::GetColorU32(i < done ? mcla::ui::kColorYellow : ImVec4(1, 1, 1, 0.18f)), 2.0f);
        }
        ImGui::Dummy(ImVec2(120.0f, 10.0f));
    }

    // The page's main button: yellow, and where pad and keyboard focus starts.
    bool Primary(const char* label) {
        ImGui::PushStyleColor(ImGuiCol_Button, mcla::ui::kColorYellow);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 0.96f, 0.35f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.80f, 0.75f, 0.0f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.05f, 0.05f, 0.05f, 1.0f));
        if (focus_primary_) {
            ImGui::SetKeyboardFocusHere();
            focus_primary_ = false;
        }
        const bool pressed = ImGui::Button(label);
        ImGui::PopStyleColor(4);
        return pressed;
    }

    // What the server says about the nick, in one line.
    void DrawNickState() {
        ImVec4 color = kDim;
        const char* title = "";
        switch (status_.check) {
            case id::Check::kOff: title = "Online is off"; break;
            case id::Check::kWorking: title = "Checking..."; break;
            case id::Check::kNoAnswer: title = "Not checked by this server"; break;
            case id::Check::kNotChecked: title = "This server does not check names"; color = kWarn; break;
            case id::Check::kVerified: title = "Verified"; color = kGood; break;
            case id::Check::kTaken: title = "Taken"; color = kBad; break;
            case id::Check::kClaimPending: title = "Coming to you"; color = kWarn; break;
            case id::Check::kMasterDown: title = "Name server unreachable"; color = kBad; break;
            case id::Check::kFailed: title = "Name check failed"; color = kBad; break;
        }
        ImGui::TextColored(color, "%s", title);
        if (status_.check == id::Check::kClaimPending && status_.claim_until) {
            const std::string when = When(status_.claim_until);
            ImGui::TextWrapped("It moves to you%s%s, unless its current owner cancels.", when.empty() ? "" : " on ",
                               when.c_str());
        }
    }

    void DrawBigNick() {
        ImGui::PushFont(nullptr, kTextSize * 1.3f);
        ImGui::TextUnformatted(id::Nick().c_str());
        ImGui::PopFont();
    }

    void DrawName() {
        Steps(1);
        Heading("Your online name");
        Note("Other players will see this name.");
        DrawBigNick();
        DrawNickState();
        ImGui::Spacing();
        if (Primary("Continue")) Go(code_.empty() ? Page::kDone : Page::kCode);
        ImGui::SameLine();
        if (ImGui::Button("Change name")) Go(Page::kChange);
        // A verified name is already this PC's: there is nothing to recover.
        if (id::KeyStored() && status_.check != id::Check::kVerified) {
            ImGui::Spacing();
            if (ImGui::Button("I already have this name on another PC")) Go(Page::kRecover);
        }
    }

    void DrawTaken() {
        Steps(1);
        Heading("That name is taken");
        Note("Pick another one, or bring it back if it is yours.");
        if (status_.check != id::Check::kTaken) {
            DrawNickState();
            if (Primary("Continue")) Go(Page::kName);
            return;
        }
        DrawChangeNick();
        ImGui::Spacing();
        if (ImGui::Button("It is mine")) Go(Page::kRecover);
        if (CanRecoverOnSite()) {
            ImGui::SameLine();
            if (ImGui::Button("Recover with Discord")) Go(Page::kSiteRecover);
        }
    }

    void DrawCodeText() { DrawCodeText(code_); }

    static void DrawCodeText(const std::string& code) {
        // Large enough to copy out by hand. PushFont with a size, since
        // SetWindowFontScale is ImGui's legacy scaling.
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
        ImGui::PushFont(nullptr, kTextSize * 1.4f);
        ImGui::TextUnformatted(code.c_str());
        ImGui::PopFont();
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }

    void DrawCode() {
        Steps(2);
        Heading("Save your recovery code");
        Note("It gets your name back on a new PC without a backup file, and it is shown only until you confirm. "
             "Anyone with it can claim the name.");
        if (code_.empty()) {
            Go(Page::kDone);
            return;
        }
        DrawCodeText();
        if (ImGui::Button("Copy")) CopyToClipboard(code_);
        ImGui::SameLine();
        if (ImGui::Button("Save backup file")) Go(Page::kBackup);
        ImGui::SameLine();
        if (Primary("I saved it")) {
            id::AcknowledgeRecoveryCode();
            root_ = page_ = Page::kDone;
            focus_primary_ = true;
        }
        ImGui::Spacing();
        if (ImGui::Button("Remind me in 30 days")) {
            id::SetRecoveryCodeRemindAfter(int64_t(std::time(nullptr)) + 30 * 24 * 60 * 60);
            Close_();
        }
        ImGui::SameLine();
        if (ImGui::Button("Don't remind me")) {
            id::SetRecoveryCodeRemindAfter(id::kNeverRemind);
            Close_();
        }
    }

    void DrawDone() {
        Steps(3);
        Heading("You are ready");
        Note("You can change any of this later in My profile in LARecomp Online.");
        if (id::GetSiteLinked() == id::SiteLinked::kNo && id::KeyStored() && !id::SiteName().empty()) {
            if (InviteDue()) PutInviteOff();  // this is the invitation
            ImGui::TextWrapped("One more thing: link your name to your Discord account, and it can bring the name back "
                               "if you lose this PC.");
            ImGui::Spacing();
            if (Primary("Link to Discord")) Go(Page::kSite);
            ImGui::SameLine();
            if (ImGui::Button("Play")) Close_();
            return;
        }
        if (Primary("Play")) Close_();
    }

    // The code again, from kManage, while it is not confirmed yet.
    void DrawKeptCode() {
        Heading("Recovery code");
        if (code_.empty()) {
            Go(Page::kManage);
            return;
        }
        Note("Write it down somewhere safe (paper, a password manager). It goes away once you confirm.");
        DrawCodeText();
        if (ImGui::Button("Copy")) CopyToClipboard(code_);
        ImGui::SameLine();
        if (Primary("I saved it")) {
            id::AcknowledgeRecoveryCode();
            Go(Page::kManage);
        }
    }

    bool Row(const char* label) { return ImGui::Button(label, ImVec2(-1.0f, 0.0f)); }

    void DrawManage() {
        if (!ImGui::BeginTable("##profile", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_BordersInnerV)) return;
        ImGui::TableNextColumn();
        DrawProfileCard();
        ImGui::TableNextColumn();
        DrawIdentity();
        ImGui::EndTable();
    }

    // Picture, description and favorite car live with the friends.
    static void DrawProfileCard() { FriendsDrawOwnCard(); }

    void DrawIdentity() {
        Heading("Online identity");
        DrawBigNick();
        DrawNickState();
        // The detail only says more than the line above when something is wrong.
        if (id::KeyStored() && status_.check != id::Check::kVerified && !status_.detail.empty())
            ImGui::TextWrapped("%s", status_.detail.c_str());
        if (id::KeyStored() && status_.incoming_until) {
            ImGui::Separator();
            DrawIncoming();
        }
        ImGui::Separator();
        if (id::KeyStored() && (status_.check == id::Check::kTaken || status_.check == id::Check::kClaimPending)) {
            if (Row("Recover this name")) Go(Page::kRecover);
        }
        if (!code_.empty() && Row("Recovery code")) Go(Page::kKeptCode);
        if (Row("Change name")) Go(Page::kChange);
        if (Row("Backup file")) Go(Page::kBackup);
        const std::string site = id::SiteName();
        if (id::KeyStored() && !site.empty() && Row(("Link to " + site).c_str())) Go(Page::kSite);
        if (status_.check != id::Check::kOff && Row("Check again")) id::CheckNow();
        ImGui::Spacing();
        if (ImGui::CollapsingHeader("Details")) {
            ImGui::TextColored(kDim, "XUID %016llX", static_cast<unsigned long long>(id::Xuid()));
            ImGui::TextColored(kDim, "Key %s", id::KeyFingerprint().c_str());
            if (!status_.relay.empty()) ImGui::TextColored(kDim, "Server %s", status_.relay.c_str());
            if (!status_.master.empty()) ImGui::TextColored(kDim, "Names by %s", status_.master.c_str());
            Note("The key stays on this PC, outside your save folder: sharing a save does not share it.");
        }
    }

    // Shown to a verified player whose name is not linked, every 30 days at most.
    void DrawInvite() {
        Heading("Protect your name");
        DrawBigNick();
        Note("Link it to your Discord account. If you lose this PC and your recovery code, Discord can bring the name "
             "back.");
        if (Primary("Link to Discord")) Go(Page::kSite);
        ImGui::Spacing();
        if (ImGui::Button("Remind me in 30 days")) Close_();
        ImGui::SameLine();
        if (ImGui::Button("Don't remind me")) {
            id::SetSiteLinkRemindAfter(id::kNeverRemind);
            Close_();
        }
    }

    // A code that registers the name on the player's website account.
    void DrawSite() {
        const std::string site = id::SiteName();
        Heading(("Link to " + site).c_str());
        Note(("Sign in at " + site + " with Discord, open Game names in your account and type the code there. If you "
              "lose this PC, that account can bring your name back.").c_str());
        DrawBigNick();
        DrawNickState();
        // The player may be typing the code, or removing the name, on the website right now.
        id::AskSiteLinked(std::chrono::seconds(30));
        if (id::GetSiteLinked() == id::SiteLinked::kYes) {
            ImGui::TextColored(kGood, "Linked");
            return;
        }
        ImGui::Spacing();
        const bool ready = !id::RestartNeeded() && status_.check == id::Check::kVerified;
        DrawSiteCode(id::SiteCode::kLink, ready, "The name has to be verified first. Go online on an official server.");
    }

    static bool CanRecoverOnSite() {
        return id::KeyStored() && !id::RestartNeeded() && !id::SiteName().empty();
    }

    // A code that brings the name to this PC, for the account it is linked to.
    void DrawSiteRecover() {
        const std::string site = id::SiteName();
        Heading("Recover with Discord");
        Note(("For a name linked to your Discord account. Sign in at " + site + ", open Game names in your account and "
              "type the code there. The name moves after 7 days, so its current owner can cancel.").c_str());
        DrawBigNick();
        DrawNickState();
        ImGui::Spacing();
        if (status_.check == id::Check::kClaimPending || status_.check == id::Check::kVerified) return;
        DrawSiteCode(id::SiteCode::kRecover, CanRecoverOnSite(), "Restart the game first.");
        // Once the code is typed, the nick server answers that the name is on its way.
        if (!id::GetSiteLink().code.empty() && ImGui::GetTime() - site_checked_ > 30.0) {
            site_checked_ = ImGui::GetTime();
            id::CheckNow();
        }
    }

    // The code of one kind with its buttons, or the button that asks for it.
    void DrawSiteCode(id::SiteCode kind, bool ready, const char* not_ready) {
        const std::string site = id::SiteName();
        id::SiteLink link = id::GetSiteLink();
        if (link.kind != kind) {
            link.code.clear();
            link.problem.clear();
        }
        if (!link.code.empty()) {
            DrawCodeText(link.code);
            ImGui::TextColored(kDim, "Works for %d:%02d", link.seconds_left / 60, link.seconds_left % 60);
            ImGui::TextColored(kWarn, "Type it only at %s. Never send it to anyone.", site.c_str());
            if (kind == id::SiteCode::kLink)
                ImGui::TextWrapped("Do not show it on a stream or in a screenshot. Whoever types it first links your name to "
                                   "their account and can take it later.");
            ImGui::Spacing();
            if (Primary("Copy")) CopyToClipboard(link.code);
#ifdef _WIN32
            ImGui::SameLine();
            if (ImGui::Button("Open the website")) {
                // An https address, or one of this PC (ParseSite).
                const std::wstring page = Utf8ToPath(id::SiteCodePage()).wstring();
                ShellExecuteW(nullptr, L"open", page.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
#endif
            ImGui::SameLine();
            if (ImGui::Button("Get a new code")) id::RequestSiteCode(kind);
            return;
        }
        const bool enabled = ready && !link.working;
        if (!enabled) ImGui::BeginDisabled();
        if (Primary("Get a code")) id::RequestSiteCode(kind);
        if (!enabled) ImGui::EndDisabled();
        if (link.working)
            ImGui::TextColored(kDim, "Asking the website...");
        else if (!link.problem.empty())
            ImGui::TextWrapped("%s", link.problem.c_str());
        else if (!ready && !id::RestartNeeded())
            ImGui::TextWrapped("%s", not_ready);
    }

    void DrawChange() {
        Heading("Change name");
        Note("Your save and your key stay with you; only the name changes.");
        DrawChangeNick();
    }

    void DrawIncoming() {
        ImGui::TextColored(kBad, "Someone is claiming your name");
        const std::string when = When(status_.incoming_until);
        const std::string moves = when.empty() ? std::string() : " It moves on " + when + ".";
        ImGui::TextWrapped(
            "Your recovery code or your Discord account was used to move \"%s\" to another PC.%s If that was "
            "not you, cancel now: you will get a new code.",
            id::Nick().c_str(), moves.c_str());
        if (ImGui::Button("Cancel the transfer")) id::RequestCancelTransfer();
    }

    // The nick belongs to someone else: file the save under another gamertag.
    // The SDK renames the save folder when user_name names a folder that does
    // not exist yet and .profile still names the current one (the same move as
    // editing user_name by hand), so the key, the XUID and the save stay with
    // the player; only the name changes. Takes effect after a restart.
    void DrawChangeNick() {
        if (nick_done_) {
            ImGui::TextColored(kGood, "Name set to %s. Restart the game to use it.", nick_done_name_.c_str());
            DrawRestartButton("Restart now##changed_nick", RestartPage::kChangedNick);
            return;
        }
        ImGui::SetNextItemWidth(FieldWidth("new name (up to 15)"));
        ImGui::InputTextWithHint("##newnick", "new name (up to 15)", newnick_, sizeof(newnick_));
        ImGui::SameLine();
        if (Primary("Use this name")) ApplyNewNick();
        if (!nick_msg_.empty()) ImGui::TextColored(kBad, "%s", nick_msg_.c_str());
    }

    void ApplyNewNick() {
        namespace pf = larecomp::profiles;
        nick_msg_.clear();
        const std::string typed = newnick_;
        const std::string name = pf::SanitizeName(typed);
        const std::string current = id::Nick();
        const std::filesystem::path root = id::UserDataRoot();
        // The rules (identity_rename.cpp) are shared with `larecomp_online_tool identity rename`.
        nick_msg_ = id::RenameProblem(typed, current, root);
        if (!nick_msg_.empty()) return;

        // The content manager only renames the folder .profile names; make it
        // name the one in use now.
        if (!pf::WriteMarker(root, current)) {
            nick_msg_ = "Could not write the save marker.";
            return;
        }
        larecomp::cvar::SetFlagByName("user_name", name);
        std::vector<pf::ConfigEdit> edits;
        edits.push_back({"user_name", pf::QuoteTomlString(name)});
        if (!pf::EditConfig(rex::platform::GetExecutableFolder() / "larecomp.toml", edits)) {
            nick_msg_ = "Could not write larecomp.toml.";
            return;
        }
        LARECOMP_APP_INFO("[identity] gamertag \"{}\" -> \"{}\" (the SDK renames the save on the next boot)",
                          current, name);
        nick_done_name_ = name;
        nick_done_ = true;
        std::memset(newnick_, 0, sizeof(newnick_));
    }

    void DrawRecover() {
        Heading("Bring your name back");
        Note("Enter the recovery code. The name moves after a few days, so its current owner can cancel.");
        ImGui::SetNextItemWidth(FieldWidth("XXXXX-XXXXX-XXXXX-XXXXX"));
        ImGui::InputTextWithHint("##code", "XXXXX-XXXXX-XXXXX-XXXXX", recover_, sizeof(recover_));
        if (Primary("Recover") && recover_[0]) {
            id::RequestRecover(recover_);
            std::memset(recover_, 0, sizeof(recover_));
        }
        ImGui::SameLine();
        if (ImGui::Button("Use a backup file")) Go(Page::kBackup);
        if (CanRecoverOnSite()) {
            ImGui::SameLine();
            if (ImGui::Button("Recover with Discord")) Go(Page::kSiteRecover);
        }
        ImGui::Spacing();
        DrawNickState();
        if (!status_.detail.empty()) ImGui::TextWrapped("%s", status_.detail.c_str());
    }

    // A text field as wide as what it is meant to hold, in the current font.
    static float FieldWidth(const char* sample) {
        return ImGui::CalcTextSize(sample).x + ImGui::GetStyle().FramePadding.x * 2.0f + 8.0f;
    }

    void DrawBackup() {
        Heading("Backup file");
        Note("A file with your key, locked with a password. Keep it off this PC.");
        ImGui::SetNextItemWidth(220.0f);
        ImGui::InputTextWithHint("##pw1", "password", pw1_, sizeof(pw1_), ImGuiInputTextFlags_Password);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(220.0f);
        ImGui::InputTextWithHint("##pw2", "again (to export)", pw2_, sizeof(pw2_), ImGuiInputTextFlags_Password);
        {
            std::lock_guard<std::mutex> lk(msg_mtx_);
            if (!picked_.empty()) {
                std::snprintf(path_, sizeof(path_), "%s", picked_.c_str());
                picked_.clear();
            }
        }
        if (path_[0] == 0) {
            const std::string p = PathToUtf8(id::DefaultBackupPath());
            std::snprintf(path_, sizeof(path_), "%s", p.c_str());
        }
        const ImGuiStyle& style = ImGui::GetStyle();
        const float browse_w = ImGui::CalcTextSize("Browse...").x + style.FramePadding.x * 2.0f;
        ImGui::SetNextItemWidth(-(browse_w + style.ItemSpacing.x));
        ImGui::InputText("##path", path_, sizeof(path_));
        ImGui::SameLine();
        const bool picking = picking_.load();
        if (picking) ImGui::BeginDisabled();
        if (ImGui::Button("Browse...")) Browse();
        if (picking) ImGui::EndDisabled();
        const bool busy = busy_.load();
        if (busy) ImGui::BeginDisabled();
        if (ImGui::Button("Export")) {
            if (std::string(pw1_) != pw2_)
                backup_msg_ = "the two passwords differ";
            else
                RunBackup(true);
        }
        ImGui::SameLine();
        if (ImGui::Button("Import")) RunBackup(false);
        if (busy) ImGui::EndDisabled();
        if (busy) {
            ImGui::SameLine();
            ImGui::TextColored(kDim, "working...");
        }
        std::string msg;
        {
            std::lock_guard<std::mutex> lk(msg_mtx_);
            msg = backup_msg_;
        }
        if (!msg.empty()) ImGui::TextWrapped("%s", msg.c_str());
    }

    void Browse() {
#ifdef _WIN32
        // The Windows dialog blocks its thread until it closes, so run it off the UI thread.
        picking_.store(true);
        const std::string start = path_;
        std::thread([this, start]() {
            const std::string file = PickBackupFile(start);
            std::lock_guard<std::mutex> lk(msg_mtx_);
            if (!file.empty()) picked_ = file;
            picking_.store(false);
        }).detach();
#else
        // SDL pumps events while the native dialog is open. Keep it on the UI thread.
        const auto pick = id::PickBackupFile<rex::ui::FileDialogConfig>(*ui_, Utf8ToPath(path_));
        if (!pick.path.empty()) {
            std::snprintf(path_, sizeof(path_), "%s", PathToUtf8(pick.path).c_str());
        } else if (!pick.unavailable.empty()) {
            std::lock_guard<std::mutex> lk(msg_mtx_);
            backup_msg_ = pick.unavailable;
        }
#endif
    }

    // Argon2 takes about a second: off the UI thread.
    void RunBackup(bool do_export) {
        busy_.store(true);
        std::string pw = pw1_;  // wiped by the worker
        const std::string path = path_;
        std::memset(pw1_, 0, sizeof(pw1_));
        std::memset(pw2_, 0, sizeof(pw2_));
        std::thread([this, do_export, pw, path]() mutable {
            std::string error;
            const std::filesystem::path file = Utf8ToPath(path);
            const bool ok = do_export ? id::ExportBackup(file, pw, &error) : id::ImportBackup(file, pw, &error);
            crypto_wipe(pw.data(), pw.size());
            std::lock_guard<std::mutex> lk(msg_mtx_);
            if (!ok || !error.empty())
                backup_msg_ = error;
            else
                backup_msg_ = do_export ? "Backup saved to " + path : "Backup imported. Restart the game.";
            busy_.store(false);
        }).detach();
    }

    void Open_(Page page) {
        g_open.store(true);
        pad_block_.Set(true);
        first_frame_ = true;
        Go(page);
    }

    void Close_() {
        g_open.store(false);
        pad_block_.Set(false);
        std::memset(pw1_, 0, sizeof(pw1_));
        std::memset(pw2_, 0, sizeof(pw2_));
        auto& io = ui_->GetImGuiIO();
        io.ConfigFlags &= ~(ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard);
        // As the mod browser does: no pad left claimed once the window is gone.
        io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
        ReleaseBrowserGamepad();
    }

    rex::ui::IUISystem* ui_;
    mcla::ui::InputBlock pad_block_;
    id::Status status_;
    std::string code_;
    std::string shown_code_;
    int64_t shown_incoming_ = 0;
    bool shown_taken_ = false;
    bool first_frame_ = false;
    double site_checked_ = 0.0;
    // Asked once each time the game runs, and again after hours of play.
    static constexpr std::chrono::seconds kAskLinkedGap{6 * 60 * 60};
    static constexpr float kTextSize = 18.0f;
    bool focus_primary_ = false;
    Page page_ = Page::kManage;
    Page root_ = Page::kManage;  // the last root page shown
    char recover_[40] = {};
    char newnick_[16] = {};
    std::string nick_msg_;
    std::string nick_done_name_;
    bool nick_done_ = false;
    RestartPage restart_failed_ = RestartPage::kNone;
    char pw1_[128] = {};
    char pw2_[128] = {};
    char path_[512] = {};
    std::atomic<bool> busy_{false};
    std::atomic<bool> picking_{false};
    std::mutex msg_mtx_;
    std::string backup_msg_;  // guarded by msg_mtx_
    std::string picked_;      // guarded by msg_mtx_: the file dialog's answer
};

}  // namespace

void StartIdentity(rex::ui::IUISystem& ui) {
    if (g_dialog) return;
    // Always in the UI system's list, drawing nothing while closed (as on 0.10); AutoOpen opens it when something
    // needs the player. The UI system owns it; its destructor clears g_dialog.
    ui.AddDialog(std::make_unique<IdentityDialog>(ui));
    id::StartClient();
}

void IdentityKeyPressed() {
    if (g_dialog) g_dialog->Toggle();
}

void IdentityPauseScreen(bool open) { g_pause_screen.store(open, std::memory_order_relaxed); }

bool IdentityCapturesInput() { return g_open.load(std::memory_order_relaxed); }

}  // namespace larecomp

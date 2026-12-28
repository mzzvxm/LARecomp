#include "imgui_theme.h"
#include "settings/immortal.h"
#include "settings/larecomp_settings.h"
#include "mc_engine/modloader/mod_session_setting.h"
#include "mc_engine/modloader/mod_session_active.h"
#include "fonts/larecomp_embedded_fonts.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>
#include <imgui_internal.h>
#include <rex/platform/file.h>
#include <rex/logging/log_category.h>
#include <rex/ui/ui_system.h>

#include "overlay_input_core.h"
#include "overlay_support.h"
#include "mc_engine/input/input_state.h"
#include "mc_engine/input/prompt_pictures.h"

namespace fs = std::filesystem;

namespace mcla::ui {

static MclaFonts g_fonts;

static void NoteChangedFont(const std::vector<unsigned char>& bytes,
                            const unsigned char* original, size_t size) {
  if (bytes.size() != size || !std::equal(bytes.begin(), bytes.end(), original))
    larecomp::mods::NoteActiveSource("fonts");
}

MclaFonts& GetFonts() {
  return g_fonts;
}

// A loose file in assets/fonts wins, so a replacement face can be tried
// without a rebuild; the embedded copy is the fallback.
static ImFont* LoadFace(ImFontAtlas* atlas, const fs::path& dir, const char* file,
                        const unsigned char* data, size_t size, float px,
                        const ImFontConfig& cfg) {
  const fs::path path = dir / file;
  if (larecomp::mods::Enabled(larecomp::mods::Route::kFonts, larecomp::mods::WithoutMods()) && fs::exists(path)) {
    if (ImFont* font = atlas->AddFontFromFileTTF(path.string().c_str(), px, &cfg)) {
      std::ifstream in(path, std::ios::binary);
      std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)),
                                       std::istreambuf_iterator<char>());
      if (!bytes.empty()) NoteChangedFont(bytes, data, size);
      return font;
    }
  }
  ImFontConfig mem_cfg = cfg;
  mem_cfg.FontDataOwnedByAtlas = false;
  return atlas->AddFontFromMemoryTTF(const_cast<unsigned char*>(data), static_cast<int>(size),
                                     px, &mem_cfg);
}

// The bytes LoadFace would load: the loose file when there is one, else the
// embedded copy.
static std::vector<unsigned char> FaceBytes(const fs::path& dir, const char* file,
                                            const unsigned char* data, size_t size) {
  const fs::path path = dir / file;
  std::error_code ec;
  if (larecomp::mods::Enabled(larecomp::mods::Route::kFonts, larecomp::mods::WithoutMods()) && fs::exists(path, ec)) {
    std::ifstream in(path, std::ios::binary);
    std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)),
                                     std::istreambuf_iterator<char>());
    if (!bytes.empty()) return bytes;
  }
  return std::vector<unsigned char>(data, data + size);
}

// Widens a face's glyphs in place: quads, advances and the advance cache. The
// SDK renderer keeps ImGui's fixed atlas, so each face has one baked set of
// glyphs that every size is drawn from, loaded when the atlas is built;
// widening that set widens the face everywhere. Each glyph is widened once:
// a glyph loaded later (a fallback, say) is caught by the count, and a rebuilt
// atlas (a new glyph set) starts over.
static void StretchFace(ImFont* font, float px, float factor) {
  struct Done {
    const ImFontBaked* baked = nullptr;
    int glyphs = 0;
  };
  static std::unordered_map<const ImFont*, Done>& done = larecomp::Leak<std::unordered_map<const ImFont*, Done>>();
  if (!font || !font->OwnerAtlas || !font->OwnerAtlas->TexIsBuilt) return;
  ImFontBaked* baked = font->GetFontBaked(px);
  if (!baked) return;
  Done& d = done[font];
  if (d.baked != baked) {
    d = {baked, 0};
    baked->FallbackAdvanceX *= factor;
  }
  for (int i = d.glyphs; i < baked->Glyphs.Size; ++i) {
    ImFontGlyph& g = baked->Glyphs[i];
    g.X0 *= factor;
    g.X1 *= factor;
    g.AdvanceX *= factor;
    if (static_cast<int>(g.Codepoint) < baked->IndexAdvanceX.Size) {
      baked->IndexAdvanceX[g.Codepoint] = g.AdvanceX;
    }
  }
  d.glyphs = baked->Glyphs.Size;
}

void LoadMclaFonts(ImFontAtlas* atlas) {
  if (!atlas) return;

  const fs::path dir = rex::platform::GetExecutableFolder() / "assets" / "fonts";

  ImFontConfig font_cfg;
  font_cfg.OversampleH = 2;
  font_cfg.OversampleV = 2;
  font_cfg.PixelSnapH = true;

  // Body text carries the game's letter spacing in its advances, so every
  // ImGui layout and measurement includes it.
  ImFontConfig body_cfg = font_cfg;
  body_cfg.GlyphExtraAdvanceX = kBodySize * kBodyTracking;
  body_cfg.RasterizerMultiply = kBodyWeight;
  g_fonts.body = LoadFace(atlas, dir, "LARecomp Font.ttf", fonts::kFontLarecomp,
                          fonts::kFontLarecompSize, kBodySize, body_cfg);

  // LARecomp Font has no '|' (it shows in a few settings descriptions);
  // LARecomp Logo Font lends its own, merged in so the body finds it.
  static const ImWchar kPipe[] = {'|', '|', 0};
  ImFontConfig pipe_cfg = body_cfg;
  pipe_cfg.MergeMode = true;
  pipe_cfg.GlyphRanges = kPipe;
  if (g_fonts.body) {
    LoadFace(atlas, dir, "LARecomp Logo Font.ttf", fonts::kFontLarecompLogo,
             fonts::kFontLarecompLogoSize, kBodySize, pipe_cfg);
  }

#if defined(_WIN32)
  // Optional Japanese font glyph merging from Windows system font, merged into
  // the body face right after it so fallback lookups find the glyphs.
  if (const char* windows_dir = std::getenv("WINDIR"); windows_dir && g_fonts.body) {
    const fs::path jp_font_path = fs::path(windows_dir) / "Fonts" / "msgothic.ttc";
    if (fs::exists(jp_font_path)) {
      ImFontConfig jp_cfg;
      jp_cfg.MergeMode = true;
      jp_cfg.OversampleH = 1;
      jp_cfg.OversampleV = 1;
      jp_cfg.PixelSnapH = true;
      jp_cfg.FontNo = 0;
      const std::string jp_font_file = jp_font_path.string();
      atlas->AddFontFromFileTTF(jp_font_file.c_str(), kBodySize, &jp_cfg,
                                atlas->GetGlyphRangesJapanese());
    }
  }
#endif

  // The titles are the same face, loaded at title size and kerned when drawn
  // (BeginPanel), so their bytes are kept for RegisterKerning.
  static std::vector<unsigned char>& title_ttf = larecomp::Leak<std::vector<unsigned char>>(
      FaceBytes(dir, "LARecomp Font.ttf", fonts::kFontLarecomp, fonts::kFontLarecompSize));
  ImFontConfig title_cfg = font_cfg;
  title_cfg.FontDataOwnedByAtlas = false;
  title_cfg.RasterizerMultiply = kBodyWeight;
  g_fonts.title = atlas->AddFontFromMemoryTTF(title_ttf.data(), static_cast<int>(title_ttf.size()),
                                              kTitleSize, &title_cfg);
  if (g_fonts.title) NoteChangedFont(title_ttf, fonts::kFontLarecomp, fonts::kFontLarecompSize);
  RegisterKerning(g_fonts.title, title_ttf, kBodyStretch);

  g_fonts.version = LoadFace(atlas, dir, "LARecomp Logo Font.ttf",
                             fonts::kFontLarecompLogo, fonts::kFontLarecompLogoSize, 18.0f,
                             font_cfg);

  // Rasterize the banner near its draw size and keep only the wordmark glyphs
  // to save atlas space. The ranges must outlive the atlas build.
  static ImVector<ImWchar>& word_ranges = larecomp::Leak<ImVector<ImWchar>>();
  if (word_ranges.empty()) {
    ImFontGlyphRangesBuilder word;
    word.AddText(kBannerWord);
    word.BuildRanges(&word_ranges);
  }
  // The banner scales down from 160 px on common screens. Its font data
  // also supplies the kerning pairs.
  static std::vector<unsigned char>& word_ttf = larecomp::Leak<std::vector<unsigned char>>(
      FaceBytes(dir, "LARecomp Logo Font Alt.ttf", fonts::kFontLarecompLogoAlt,
                fonts::kFontLarecompLogoAltSize));
  ImFontConfig banner_cfg = font_cfg;
  banner_cfg.FontDataOwnedByAtlas = false;
  banner_cfg.OversampleH = 1;
  banner_cfg.OversampleV = 1;
  banner_cfg.GlyphRanges = word_ranges.Data;
  g_fonts.banner = atlas->AddFontFromMemoryTTF(word_ttf.data(), static_cast<int>(word_ttf.size()),
                                               160.0f, &banner_cfg);
  if (g_fonts.banner) NoteChangedFont(word_ttf, fonts::kFontLarecompLogoAlt, fonts::kFontLarecompLogoAltSize);
  RegisterKerning(g_fonts.banner, word_ttf);

  if (g_fonts.body) {
    ImGui::GetIO().FontDefault = g_fonts.body;
  }

  // The body faces are stretched once their glyphs exist, which with the
  // fixed atlas is after the SDK builds it: a hook after every NewFrame
  // checks, and stretches again only if the atlas was rebuilt since.
  static bool hooked = false;
  if (!hooked) {
    hooked = true;
    ImGuiContextHook hook;
    hook.Type = ImGuiContextHookType_NewFramePost;
    hook.Callback = [](ImGuiContext*, ImGuiContextHook*) {
      StretchFace(g_fonts.body, kBodySize, kBodyStretch);
      StretchFace(g_fonts.title, kTitleSize, kBodyStretch);
    };
    ImGui::AddContextHook(ImGui::GetCurrentContext(), &hook);
  }

  REXLOG_INFO("[ui] Loaded the LARecomp fonts (body and titles, logo, banner)");
}

// The window rounding ApplyMclaTheme sets, which EnsureMclaTheme tests to know the style is still LARecomp's
// (the UI system's own default is the Metrics value, 0).
static constexpr float kThemeWindowRounding = 16.0f;

void ApplyMclaTheme(ImGuiStyle& style, rex::ui::Style* ui_style) {
  style.FontSizeBase = kBodySize;

  // --- Rounding & Geometry ---
  // In-game panels: a large-radius frosted bezel around a smaller-radius body.
  // Plain windows (the SDK's settings, console, achievements) get the bezel as
  // a thick translucent border.
  style.WindowRounding    = kThemeWindowRounding;
  style.ChildRounding     = 8.0f;
  style.FrameRounding     = 4.0f;
  style.PopupRounding     = 10.0f;
  style.ScrollbarRounding = 2.0f;
  style.GrabRounding      = 2.0f;
  style.TabRounding       = 6.0f;
  style.WindowTitleAlign  = ImVec2(0.0f, 0.5f);

  // --- Borders ---
  style.WindowBorderSize  = 3.0f;
  style.ChildBorderSize   = 1.0f;
  style.FrameBorderSize   = 1.0f;
  style.PopupBorderSize   = 2.0f;
  style.TabBorderSize     = 0.0f;

  // --- Spacing & Padding ---
  style.WindowPadding     = ImVec2(18.0f, 14.0f);
  style.FramePadding      = ImVec2(10.0f, 5.0f);
  style.ItemSpacing       = ImVec2(10.0f, 7.0f);
  style.ItemInnerSpacing  = ImVec2(8.0f, 5.0f);
  style.CellPadding       = ImVec2(8.0f, 4.0f);
  style.TouchExtraPadding = ImVec2(0.0f, 0.0f);
  style.IndentSpacing     = 20.0f;
  // The game's scrollbar is a thin rail with a small teal thumb.
  style.ScrollbarSize     = 6.0f;
  style.GrabMinSize       = 10.0f;

  // --- Colors, sampled from the game's menus (pause/options, GPS, missions) ---
  // Panel near-black #0A0A0A, frosted bezel #D6D6CF, title yellow #F2E305,
  // selection teal #33D6D6 over a dark teal bar #0E6E6D, text #E8E8E0.
  ImVec4* colors = style.Colors;

  colors[ImGuiCol_Text]                  = kColorTextWhite;
  colors[ImGuiCol_TextDisabled]          = kColorTextDim;

  colors[ImGuiCol_WindowBg]              = kColorDarkBg;
  colors[ImGuiCol_ChildBg]               = kColorChildBg;
  colors[ImGuiCol_PopupBg]               = kColorPopupBg;

  colors[ImGuiCol_Border]                = kColorBorder;
  colors[ImGuiCol_BorderShadow]          = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);

  // Frames & Inputs: the options checkbox is a white-outlined dark box.
  colors[ImGuiCol_FrameBg]               = ImVec4(0.02f, 0.02f, 0.02f, 0.85f);
  colors[ImGuiCol_FrameBgHovered]        = ImVec4(0.05f, 0.30f, 0.30f, 0.70f);
  colors[ImGuiCol_FrameBgActive]         = ImVec4(0.05f, 0.43f, 0.43f, 0.80f);

  colors[ImGuiCol_TitleBg]               = ImVec4(0.03f, 0.03f, 0.03f, 0.96f);
  colors[ImGuiCol_TitleBgActive]         = ImVec4(0.05f, 0.05f, 0.05f, 1.00f);
  colors[ImGuiCol_TitleBgCollapsed]      = ImVec4(0.03f, 0.03f, 0.03f, 0.80f);
  colors[ImGuiCol_MenuBarBg]             = ImVec4(0.06f, 0.06f, 0.06f, 0.95f);

  colors[ImGuiCol_ScrollbarBg]           = ImVec4(1.00f, 1.00f, 1.00f, 0.06f);
  colors[ImGuiCol_ScrollbarGrab]         = ImVec4(0.20f, 0.84f, 0.84f, 0.80f);
  colors[ImGuiCol_ScrollbarGrabHovered]  = kColorCyanGlow;
  colors[ImGuiCol_ScrollbarGrabActive]   = kColorCyanGlow;

  colors[ImGuiCol_CheckMark]             = ImVec4(0.95f, 0.95f, 0.92f, 1.00f);
  colors[ImGuiCol_SliderGrab]            = kColorCyan;
  colors[ImGuiCol_SliderGrabActive]      = kColorCyanGlow;

  colors[ImGuiCol_Button]                = ImVec4(0.10f, 0.10f, 0.10f, 0.85f);
  colors[ImGuiCol_ButtonHovered]         = ImVec4(0.05f, 0.43f, 0.43f, 0.85f);
  colors[ImGuiCol_ButtonActive]          = ImVec4(0.11f, 0.61f, 0.60f, 0.95f);

  // Headers: the selection is a dark teal bar with teal text on top.
  colors[ImGuiCol_Header]                = ImVec4(0.055f, 0.43f, 0.43f, 0.85f);
  colors[ImGuiCol_HeaderHovered]         = ImVec4(0.05f, 0.35f, 0.35f, 0.60f);
  colors[ImGuiCol_HeaderActive]          = ImVec4(0.09f, 0.55f, 0.55f, 0.90f);

  // Separators: the faint hairlines between list rows.
  colors[ImGuiCol_Separator]             = ImVec4(1.00f, 1.00f, 1.00f, 0.14f);
  colors[ImGuiCol_SeparatorHovered]      = ImVec4(0.20f, 0.84f, 0.84f, 0.70f);
  colors[ImGuiCol_SeparatorActive]       = kColorCyanGlow;

  colors[ImGuiCol_ResizeGrip]            = ImVec4(0.20f, 0.84f, 0.84f, 0.20f);
  colors[ImGuiCol_ResizeGripHovered]     = ImVec4(0.20f, 0.84f, 0.84f, 0.60f);
  colors[ImGuiCol_ResizeGripActive]      = kColorCyanGlow;

  colors[ImGuiCol_Tab]                   = ImVec4(0.08f, 0.08f, 0.08f, 0.85f);
  colors[ImGuiCol_TabHovered]            = ImVec4(0.05f, 0.43f, 0.43f, 0.75f);
  colors[ImGuiCol_TabActive]             = ImVec4(0.06f, 0.06f, 0.06f, 1.00f);
  colors[ImGuiCol_TabUnfocused]          = ImVec4(0.07f, 0.07f, 0.07f, 0.75f);
  colors[ImGuiCol_TabUnfocusedActive]    = ImVec4(0.10f, 0.10f, 0.10f, 0.85f);

  // Plots / Meters: the rep and tuner meters are teal.
  colors[ImGuiCol_PlotLines]             = kColorCyan;
  colors[ImGuiCol_PlotLinesHovered]      = kColorYellow;
  colors[ImGuiCol_PlotHistogram]         = kColorCyan;
  colors[ImGuiCol_PlotHistogramHovered]  = kColorYellow;

  // The game's selected tab: a lit teal rule over a dark tab, no blue.
  colors[ImGuiCol_TabSelectedOverline]        = kColorCyan;
  colors[ImGuiCol_TabDimmedSelectedOverline]  = ImVec4(0.20f, 0.84f, 0.84f, 0.40f);

  // Tables: the list grooves, no zebra striping.
  colors[ImGuiCol_TableHeaderBg]         = ImVec4(0.10f, 0.10f, 0.10f, 0.90f);
  colors[ImGuiCol_TableBorderStrong]     = ImVec4(1.00f, 1.00f, 1.00f, 0.16f);
  colors[ImGuiCol_TableBorderLight]      = ImVec4(1.00f, 1.00f, 1.00f, 0.08f);
  colors[ImGuiCol_TableRowBg]            = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
  colors[ImGuiCol_TableRowBgAlt]         = ImVec4(1.00f, 1.00f, 1.00f, 0.025f);

  colors[ImGuiCol_InputTextCursor]       = kColorCyanGlow;
  colors[ImGuiCol_TextLink]              = kColorCyan;
  colors[ImGuiCol_TreeLines]             = ImVec4(1.00f, 1.00f, 1.00f, 0.14f);
  colors[ImGuiCol_DragDropTarget]        = kColorYellow;
  colors[ImGuiCol_DragDropTargetBg]      = ImVec4(0.95f, 0.89f, 0.02f, 0.10f);
  colors[ImGuiCol_UnsavedMarker]         = kColorYellow;

  // Pad/keyboard navigation: the cursor ring is the selection teal.
  colors[ImGuiCol_NavCursor]             = kColorCyanGlow;
  colors[ImGuiCol_NavWindowingHighlight] = ImVec4(0.95f, 0.95f, 0.92f, 0.70f);
  colors[ImGuiCol_NavWindowingDimBg]     = ImVec4(0.01f, 0.01f, 0.01f, 0.40f);

  colors[ImGuiCol_TextSelectedBg]        = ImVec4(0.20f, 0.84f, 0.84f, 0.35f);
  colors[ImGuiCol_ModalWindowDimBg]      = ImVec4(0.01f, 0.01f, 0.01f, 0.60f);

  // Per-overlay styling: what the SDK's own overlays (the achievement toast, the console, the settings and debug
  // overlays) draw with. The palette and metrics of rex::ui::Style are NOT touched except for the toast's size:
  // the UI system re-applies its default ImGui style whenever they differ from what it applied last, which would
  // undo the lines above (EnsureMclaTheme puts them back, once, at the next frame, for the same reason).
  if (ui_style) {
    using rex::ui::FromImVec4;
    ui_style->achievements.header_text       = FromImVec4(kColorYellow);
    ui_style->achievements.unlocked_title    = FromImVec4(kColorCyan);
    ui_style->achievements.unlocked_desc     = FromImVec4(ImVec4(0.85f, 0.92f, 0.90f, 1.00f));
    ui_style->achievements.locked_title      = FromImVec4(ImVec4(0.68f, 0.68f, 0.65f, 1.00f));
    ui_style->achievements.locked_desc       = FromImVec4(ImVec4(0.48f, 0.48f, 0.46f, 1.00f));
    ui_style->achievements.badge_gamerscore  = FromImVec4(kColorYellow);
    ui_style->achievements.row_unlocked_bg   = FromImVec4(ImVec4(0.05f, 0.35f, 0.35f, 0.40f));
    ui_style->achievements.progress_bar      = FromImVec4(kColorCyan);
    ui_style->achievements.window_padding    = rex::Vec2{18.0f, 14.0f};
    ui_style->achievements.item_spacing      = rex::Vec2{10.0f, 7.0f};

    ui_style->toast.title                    = FromImVec4(kColorYellow);
    ui_style->toast.text                     = FromImVec4(kColorTextWhite);

    ui_style->console.level[1]               = FromImVec4(kColorCyan);
    ui_style->console.level[2]               = FromImVec4(kColorTextWhite);
    ui_style->console.level[3]               = FromImVec4(kColorYellow);
    ui_style->console.completion_bg          = FromImVec4(ImVec4(0.05f, 0.05f, 0.05f, 0.96f));
    ui_style->console.completion_highlight   = FromImVec4(ImVec4(0.05f, 0.43f, 0.43f, 0.70f));

    ui_style->debug.muted_text               = FromImVec4(ImVec4(0.91f, 0.91f, 0.88f, 0.40f));

    // Cyan is the selection color in the game's menus, so live settings read
    // as plain text; yellow flags the ones that wait for a restart.
    ui_style->settings.warning               = FromImVec4(kColorYellow);
    ui_style->settings.lifecycle_hot_reload  = FromImVec4(kColorTextWhite);
    ui_style->settings.lifecycle_restart     = FromImVec4(kColorYellow);
    ui_style->settings.lifecycle_init_only   = FromImVec4(ImVec4(0.80f, 0.36f, 0.32f, 1.00f));
    ui_style->settings.lifecycle_unknown     = FromImVec4(kColorTextWhite);

    // The SDK's toast (4.5 s; the only toast LARecomp does not draw itself: the SDK adds it when the title starts)
    // is a fixed window of this size with the heading and "<name> (<score>G)" under it, in the body face, which
    // is larger than the SDK's own font. CHECK: sizes picked by arithmetic, to be looked at in a run.
    ui_style->metrics.toast_width            = 470.0f;
    ui_style->metrics.toast_height           = 100.0f;
    ui_style->metrics.toast_stack_height     = 116.0f;
    ui_style->metrics.toast_rounding         = 12.0f;
    ui_style->metrics.row_rounding           = 4.0f;
    ui_style->metrics.window_alpha.toast     = 0.92f;
  }
}

// CHECK: the fonts are added in the first Draw, after NewFrame, so a dialog drawn in that very frame (right after the keeper) still uses the default
// font once; ImGui's FontDefault takes effect from the next frame. The keeper is the first dialog, so only a dialog added before the first frame meets it.
void EnsureMclaTheme() {
  if (!ImGui::GetCurrentContext()) return;
  // First draw: the fonts. They are added here, with the ImGui context current, because IUISystem::GetFonts hands
  // out the atlas but ImGui's own calls (FontDefault, the context hook) need the context, which only a dialog's
  // Draw has. The 1.92 atlas is dynamic: glyphs are baked when text uses them, and the textures follow with the
  // renderer's next pass.
  static bool fonts_loaded = false;
  if (!fonts_loaded) {
    fonts_loaded = true;
    LoadMclaFonts(ImGui::GetIO().Fonts);
  }
  ImGuiStyle& style = ImGui::GetStyle();
  if (style.WindowRounding != kThemeWindowRounding) {
    ApplyMclaTheme(style, nullptr);
  }
}

namespace {

std::atomic<bool> g_wants_mouse{false};
std::atomic<bool> g_wants_keyboard{false};
std::atomic<bool> g_pointer_held_by_panel{false};

// Drawn first every frame (it is the first dialog added): puts the fonts and the style in place before any other
// dialog, the SDK's toast included, draws.
class ThemeKeeper final : public rex::ui::DialogBase {
 public:
  bool Draw(ImGuiIO& io) override {
    EnsureMclaTheme();
    g_wants_mouse.store(io.WantCaptureMouse, std::memory_order_relaxed);
    g_wants_keyboard.store(io.WantCaptureKeyboard, std::memory_order_relaxed);
    return true;
  }
  bool NeedsContinuousPaint() const override { return false; }
};

}  // namespace

bool OverlayWantsMouse() { return g_wants_mouse.load(std::memory_order_relaxed); }
bool OverlayWantsKeyboard() { return g_wants_keyboard.load(std::memory_order_relaxed); }
void SetPointerHeldByPanel(bool held) { g_pointer_held_by_panel.store(held, std::memory_order_relaxed); }
bool PointerHeldByPanel() { return g_pointer_held_by_panel.load(std::memory_order_relaxed); }

void InstallMclaTheme(rex::ui::IUISystem& ui) {
  // The SDK's Style (its overlays' colours and the toast's size) and ImGui's own style, which the UI system applies
  // from the palette on its first frame after this; the keeper puts ours back right after, in the same frame.
  ApplyMclaTheme(ui.GetImGuiStyle(), &ui.GetStyle());
  ui.AddDialog(std::make_unique<ThemeKeeper>());
}

// --- Panels -------------------------------------------------------------------------

namespace {

// Panel geometry, measured off the game's options menu at 1080p.
constexpr float kBezel = 7.0f;           // frosted ring around the body
constexpr float kInner = 16.0f;          // padding inside the dark body
constexpr float kFooterPad = 7.0f;       // vertical padding inside the footer bar
constexpr float kGap = 5.0f;             // bezel showing between body and footer
constexpr float kOuterRounding = 18.0f;
constexpr float kBodyRounding = 10.0f;

// How much wider than kerned the titles are spaced, as a share of their size:
// the game's "RACE RESULTS" runs ~9.7 cap heights where the face, kerned and
// stretched (kBodyStretch), gives 9.0.
constexpr float kTitleTracking = 0.033f;
ImU32 g_title_color = 0;  // for DrawKerned's color callback

struct PanelState {
  bool visible = false;
  ImGuiWindowFlags flags = 0;
  std::span<const Prompt> prompts;
  float footer_px = kSmallSize;  // the footer prompts' font size
};
PanelState g_panel;

// IM_COL32 under the current style alpha, so fading toasts fade the chrome too.
ImU32 Col(int r, int g, int b, int a) {
  return IM_COL32(r, g, b, static_cast<int>(a * ImGui::GetStyle().Alpha));
}

float FooterHeight() {
  return g_panel.footer_px + 2.0f * kFooterPad;
}

void DrawIcon(ImDrawList* draw, ImVec2 c, float r, PanelIcon icon) {
  // The dashed yellow ring every in-game title carries.
  constexpr float kPi = 3.14159265f;
  constexpr int kDashes = 10;
  constexpr float kStep = 2.0f * kPi / kDashes;
  for (int i = 0; i < kDashes; ++i) {
    const float a0 = i * kStep - kPi * 0.5f;
    draw->PathArcTo(c, r, a0, a0 + kStep * 0.6f, 6);
    draw->PathStroke(Col(242, 226, 5, 255), 0, std::max(2.0f, r * 0.16f));
  }

  const ImU32 white = Col(240, 240, 235, 255);
  const float s = r * 0.6f;
  switch (icon) {
    case PanelIcon::kCheck: {
      const ImVec2 pts[] = {ImVec2(c.x - s * 0.65f, c.y + s * 0.05f),
                            ImVec2(c.x - s * 0.15f, c.y + s * 0.50f),
                            ImVec2(c.x + s * 0.70f, c.y - s * 0.50f)};
      draw->AddPolyline(pts, 3, white, 0, std::max(2.5f, r * 0.2f));
      break;
    }
    case PanelIcon::kAlert:
      draw->AddRectFilled(ImVec2(c.x - s * 0.17f, c.y - s * 0.75f),
                          ImVec2(c.x + s * 0.17f, c.y + s * 0.25f), white, 1.0f);
      draw->AddCircleFilled(ImVec2(c.x, c.y + s * 0.62f), s * 0.2f, white);
      break;
    case PanelIcon::kPause:
      draw->AddRectFilled(ImVec2(c.x - s * 0.5f, c.y - s * 0.6f),
                          ImVec2(c.x - s * 0.15f, c.y + s * 0.6f), white, 1.0f);
      draw->AddRectFilled(ImVec2(c.x + s * 0.15f, c.y - s * 0.6f),
                          ImVec2(c.x + s * 0.5f, c.y + s * 0.6f), white, 1.0f);
      break;
    case PanelIcon::kInfo:
      draw->AddCircleFilled(ImVec2(c.x, c.y - s * 0.6f), s * 0.2f, white);
      draw->AddRectFilled(ImVec2(c.x - s * 0.17f, c.y - s * 0.25f),
                          ImVec2(c.x + s * 0.17f, c.y + s * 0.75f), white, 1.0f);
      break;
    case PanelIcon::kGamepad: {
      const ImU32 dark = Col(16, 16, 16, 255);
      draw->AddRectFilled(ImVec2(c.x - s * 0.9f, c.y - s * 0.45f),
                          ImVec2(c.x + s * 0.9f, c.y + s * 0.55f), white, s * 0.4f);
      const ImVec2 pad(c.x - s * 0.42f, c.y + s * 0.03f);
      draw->AddRectFilled(ImVec2(pad.x - s * 0.24f, pad.y - s * 0.07f),
                          ImVec2(pad.x + s * 0.24f, pad.y + s * 0.07f), dark);
      draw->AddRectFilled(ImVec2(pad.x - s * 0.07f, pad.y - s * 0.24f),
                          ImVec2(pad.x + s * 0.07f, pad.y + s * 0.24f), dark);
      draw->AddCircleFilled(ImVec2(c.x + s * 0.32f, c.y + s * 0.12f), s * 0.1f, dark);
      draw->AddCircleFilled(ImVec2(c.x + s * 0.55f, c.y - s * 0.08f), s * 0.1f, dark);
      break;
    }
    case PanelIcon::kSave: {
      // A floppy disk: the body with its clipped corner, the metal shutter
      // (with its window) at the top, the label at the bottom.
      const ImU32 dark = Col(16, 16, 16, 255);
      const ImVec2 body[] = {ImVec2(c.x - s * 0.68f, c.y - s * 0.68f),
                             ImVec2(c.x + s * 0.42f, c.y - s * 0.68f),
                             ImVec2(c.x + s * 0.68f, c.y - s * 0.42f),
                             ImVec2(c.x + s * 0.68f, c.y + s * 0.68f),
                             ImVec2(c.x - s * 0.68f, c.y + s * 0.68f)};
      draw->AddConvexPolyFilled(body, 5, white);
      draw->AddRectFilled(ImVec2(c.x - s * 0.40f, c.y - s * 0.68f),
                          ImVec2(c.x + s * 0.30f, c.y - s * 0.18f), dark);
      draw->AddRectFilled(ImVec2(c.x + s * 0.06f, c.y - s * 0.60f),
                          ImVec2(c.x + s * 0.20f, c.y - s * 0.26f), white);
      draw->AddRectFilled(ImVec2(c.x - s * 0.46f, c.y + s * 0.10f),
                          ImVec2(c.x + s * 0.46f, c.y + s * 0.56f), dark, s * 0.06f);
      break;
    }
    case PanelIcon::kNone:
      break;
  }
}

// The ink of a line in the current font and size, relative to where it is
// drawn: its advance includes the body's letter spacing after the last glyph,
// and the body face's caps sit low on their line, so centering a key on its
// advance and line box leaves it left and low of its badge.
ImVec4 InkBox(const char* text) {
  ImFontBaked* baked = ImGui::GetFont()->GetFontBaked(ImGui::GetFontSize());
  const float k = ImGui::GetFontSize() / baked->Size;
  ImVec4 box(FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX);
  float x = 0.0f;
  for (const char* c = text; *c; ++c) {
    const ImFontGlyph* g = baked->FindGlyph(static_cast<unsigned char>(*c));
    if (g->Visible) {
      box.x = std::min(box.x, x + g->X0 * k);
      box.y = std::min(box.y, g->Y0 * k);
      box.z = std::max(box.z, x + g->X1 * k);
      box.w = std::max(box.w, g->Y1 * k);
    }
    x += g->AdvanceX * k;
  }
  return box.x <= box.z ? box : ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
}

float BadgeWidth(const char* key) {
  const ImVec4 ink = InkBox(key);
  return std::strlen(key) == 1 ? g_panel.footer_px + 4.0f : (ink.z - ink.x) + 14.0f;
}

static_assert(kPadA == int(larecomp::prompts::Slot::A) && kPadB == int(larecomp::prompts::Slot::B) && kPadY == int(larecomp::prompts::Slot::Y) &&
              kPadRB == int(larecomp::prompts::Slot::RB) && kPadDpad == int(larecomp::prompts::Slot::Dpad));

struct PadPicture {
  ImGuiContext* context = nullptr;
  uint32_t version = 0;
  float aspect = 1.0f;
  std::unique_ptr<IconTexture> icon;
};
struct RetiredPicture {
  int frame = 0;
  std::unique_ptr<IconTexture> icon;
};

// The picture the game's prompts show for a pad button, as a texture of our own. Null with the keyboard in use, or
// before the game has loaded its pictures. UI thread.
const PadPicture* PadIcon(int pad) {
  namespace prompts = larecomp::prompts;
  if (pad < 0 || pad >= prompts::kSlotCount || larecomp::input::ActiveGlyphFamily() == larecomp::input::GlyphFamily::Keyboard) return nullptr;
  static auto& cache = larecomp::Leak<std::array<PadPicture, prompts::kSlotCount>>();
  static auto& retired = larecomp::Leak<std::vector<RetiredPicture>>();
  const int frame = ImGui::GetFrameCount();
  // A replaced texture may still be in this frame's draw lists: it is freed a few frames later.
  std::erase_if(retired, [frame](const RetiredPicture& r) { return frame > r.frame + 2; });

  PadPicture& p = cache[pad];
  if (p.context != ImGui::GetCurrentContext()) {
    (void)p.icon.release();  // made under a context that is gone
    p.context = ImGui::GetCurrentContext();
    p.version = 0;
  }
  prompts::Bitmap picture;
  if (prompts::Pictures().Take(static_cast<prompts::Slot>(pad), p.version, picture)) {
    if (p.icon) retired.push_back({frame, std::move(p.icon)});
    if (!picture.empty()) {
      p.aspect = float(picture.width) / float(picture.height);
      p.icon = IconTexture::Create(int(picture.width), int(picture.height), picture.rgba.data());
    }
  }
  return p.icon ? &p : nullptr;
}

// The height of a button's picture in a footer.
float PadIconSize() {
  return g_panel.footer_px + 8.0f;
}

float PromptWidth(const Prompt& p) {
  const PadPicture* picture = PadIcon(p.pad);
  return ImGui::CalcTextSize(p.label).x + 6.0f + (picture ? PadIconSize() * picture->aspect : BadgeWidth(p.key));
}

// "ACCEPT (A)": a light label, then the key on a colored badge -- a circle for
// a single letter as on the pad, a pill for a keyboard key name.
void DrawPrompt(ImDrawList* draw, ImVec2 pos, const Prompt& p, bool hovered) {
  const float label_w = ImGui::CalcTextSize(p.label).x;
  draw->AddText(pos, hovered ? Col(255, 255, 255, 255) : Col(200, 200, 194, 255), p.label);

  const float h = g_panel.footer_px + 4.0f;
  const float x = pos.x + label_w + 6.0f;
  const float y = pos.y - 2.0f;
  if (const PadPicture* picture = PadIcon(p.pad)) {
    const float size = PadIconSize();
    const float top = y + (h - size) * 0.5f;
    draw->AddImage(picture->icon->Ref(), ImVec2(x, top), ImVec2(x + size * picture->aspect, top + size), ImVec2(0.0f, 0.0f),
                   ImVec2(1.0f, 1.0f), Col(255, 255, 255, static_cast<int>(255 * ImGui::GetStyle().Alpha)));
    return;
  }
  const float w = BadgeWidth(p.key);
  const ImU32 fill = (p.key_color & ~IM_COL32_A_MASK) |
                     (static_cast<ImU32>(255 * ImGui::GetStyle().Alpha) << IM_COL32_A_SHIFT);
  draw->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), fill, h * 0.5f);
  // Dark lettering on the light badges (neutral, yellow), white on the rest.
  const int luma = (299 * static_cast<int>((p.key_color >> IM_COL32_R_SHIFT) & 0xFF) +
                    587 * static_cast<int>((p.key_color >> IM_COL32_G_SHIFT) & 0xFF) +
                    114 * static_cast<int>((p.key_color >> IM_COL32_B_SHIFT) & 0xFF)) / 1000;
  const ImU32 key_text = luma > 150 ? Col(16, 16, 16, 255) : Col(250, 250, 250, 255);
  // Centered on its ink, not its advance and line box.
  const ImVec4 ink = InkBox(p.key);
  draw->AddText(ImVec2(x + (w - (ink.z - ink.x)) * 0.5f - ink.x, y + (h - (ink.w - ink.y)) * 0.5f - ink.y),
                key_text, p.key);
}

}  // namespace

bool PadButtonImage(int pad, float size) {
  const PadPicture* picture = PadIcon(pad);
  if (!picture) return false;
  ImGui::Image(picture->icon->Ref(), ImVec2(size * picture->aspect, size));
  return true;
}

const char* CloseKeyLabel(const char* dialog) {
  const larecomp::input::GlyphFamily family = larecomp::input::ActiveGlyphFamily();
  const char* word = CloseKeyWord(family);
  // One line per dialog when its prompt changes (and the first time it draws), not one per frame; the dialogs draw on the UI thread only.
  static std::unordered_map<std::string, int>& logged = larecomp::Leak<std::unordered_map<std::string, int>>();
  const std::string key = dialog ? dialog : "dialog";
  auto [at, fresh] = logged.try_emplace(key, static_cast<int>(family));
  if (fresh || at->second != static_cast<int>(family)) {
    at->second = static_cast<int>(family);
    REXLOG_INFO("[ui] the {}'s close prompt says {} (glyphs: {})", key, word,
                family == larecomp::input::GlyphFamily::Xbox          ? "Xbox"
                : family == larecomp::input::GlyphFamily::PlayStation ? "PlayStation"
                                                                      : "keyboard");
  }
  return word;
}

bool BeginPanel(const char* id, const char* title, PanelIcon icon, ImGuiWindowFlags flags,
                std::span<const Prompt> prompts, float title_size) {
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(kBezel + kInner, kBezel + kFooterPad));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  g_panel.flags = flags;
  g_panel.prompts = prompts;
  // A panel drawn larger than the body size (the save picker) gets larger
  // prompts to match; smaller ones keep them readable at the small size.
  g_panel.footer_px = std::max(kSmallSize, kSmallSize * ImGui::GetFontSize() / kBodySize);
  g_panel.visible = ImGui::Begin(id, nullptr,
                                 flags | ImGuiWindowFlags_NoTitleBar |
                                     ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoCollapse);
  // Begin has latched the padding; children and popups inside use the theme's.
  ImGui::PopStyleVar(2);
  if (!g_panel.visible) {
    return false;
  }

  // The chrome is painted up front from this frame's window rect. The footer
  // is always the same height, so the body's bottom edge is known before any
  // content is laid out; EndPanel just has to land the prompts in that bar.
  ImDrawList* draw = ImGui::GetWindowDrawList();
  const ImVec2 p0 = ImGui::GetWindowPos();
  const ImVec2 p1(p0.x + ImGui::GetWindowWidth(), p0.y + ImGui::GetWindowHeight());
  draw->AddRectFilled(p0, p1, Col(205, 205, 200, 64), kOuterRounding);
  draw->AddRect(ImVec2(p0.x + 1.0f, p0.y + 1.0f), ImVec2(p1.x - 1.0f, p1.y - 1.0f),
                Col(236, 236, 230, 170), kOuterRounding, 0, 2.0f);
  float body_bottom = p1.y - kBezel;
  if (!prompts.empty()) {
    const float bar_top = body_bottom - FooterHeight();
    draw->AddRectFilled(ImVec2(p0.x + kBezel, bar_top), ImVec2(p1.x - kBezel, body_bottom),
                        Col(18, 18, 18, 240), kBodyRounding);
    body_bottom = bar_top - kGap;
  }
  draw->AddRectFilled(ImVec2(p0.x + kBezel, p0.y + kBezel), ImVec2(p1.x - kBezel, body_bottom),
                      Col(8, 8, 8, 232), kBodyRounding);

  // Title row: the ring and the heavy yellow caps.
  ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (kInner * 0.6f - kFooterPad));
  if (title && title[0] != '\0') {
    // The ring stands taller than the caps, as on the game's titles, with the
    // title centered on it; small titles (toasts) keep a ring that still reads.
    const float r = std::max(title_size * 0.5f, 13.0f);
    const float row_h = std::max(r * 2.0f, title_size);
    const float row_y = ImGui::GetCursorPosY();
    if (icon != PanelIcon::kNone) {
      const ImVec2 at = ImGui::GetCursorScreenPos();
      ImGui::Dummy(ImVec2(r * 2.0f, row_h));
      DrawIcon(draw, ImVec2(at.x + r, at.y + row_h * 0.5f), r, icon);
      ImGui::SameLine(0.0f, title_size * 0.3f);
    }
    // The game's titles are the menu face set heavier and wider than the
    // rows: kerned, spaced out, and drawn twice a pixel apart for weight.
    ImFont* font = g_fonts.title ? g_fonts.title : ImGui::GetFont();
    const float tracking = title_size * kTitleTracking;
    const float bold = std::max(1.0f, title_size / kTitleSize);
    float width = 0.0f;
    KernedOrigins(font, title_size, title, &width, tracking);
    // Centered on the caps, not the line: the face's caps sit low on it.
    ImFontBaked* baked = font->GetFontBaked(title_size);
    const ImFontGlyph* cap = baked->FindGlyph('H');
    const float cap_mid = (cap->Y0 + cap->Y1) * 0.5f * title_size / baked->Size;
    // The cursor is at the row's top here (beside the ring, or on its own).
    ImGui::SetCursorPosY(row_y);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float y = at.y + row_h * 0.5f - cap_mid;
    g_title_color = ImGui::GetColorU32(kColorYellow);
    auto color = [](size_t) { return g_title_color; };
    DrawKerned(draw, font, title_size, ImVec2(at.x, y), title, color, tracking);
    DrawKerned(draw, font, title_size, ImVec2(at.x + bold, y), title, color, tracking);
    ImGui::Dummy(ImVec2(width + bold, row_h));
  }
  return true;
}

int EndPanel() {
  int clicked = -1;
  const std::span<const Prompt> prompts = g_panel.prompts;
  if (g_panel.visible) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetWindowPos();
    const ImVec2 p1(p0.x + ImGui::GetWindowWidth(), p0.y + ImGui::GetWindowHeight());
    const float spacing = ImGui::GetStyle().ItemSpacing.y;
    const float content_end = ImGui::GetCursorScreenPos().y - spacing;

    if (prompts.empty()) {
      // Bottom padding of the body; the window padding only covers kFooterPad.
      ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, content_end));
      ImGui::Dummy(ImVec2(0.0f, kInner - kFooterPad));
    } else {
      // The footer bar's text line, where BeginPanel painted the bar. An
      // auto-sized window settles on exactly that spot from the content's end;
      // a fixed-size one has it pinned to the bottom edge.
      const float pinned = p1.y - kBezel - kFooterPad - g_panel.footer_px;
      float text_y = content_end + kInner + kGap + kFooterPad;
      if (!(g_panel.flags & ImGuiWindowFlags_AlwaysAutoResize)) {
        text_y = std::max(text_y, pinned);
      }

      ImGui::PushFont(g_fonts.body, g_panel.footer_px);
      float total = 0.0f;
      for (const Prompt& p : prompts) {
        total += PromptWidth(p);
      }
      constexpr float kPromptGap = 20.0f;
      total += kPromptGap * static_cast<float>(prompts.size() - 1);
      float x = p1.x - kBezel - kInner - total;
      for (size_t i = 0; i < prompts.size(); ++i) {
        const float w = PromptWidth(prompts[i]);
        ImGui::SetCursorScreenPos(ImVec2(x, text_y));
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::InvisibleButton("##prompt", ImVec2(w, g_panel.footer_px))) {
          clicked = static_cast<int>(i);
        }
        ImGui::PopID();
        DrawPrompt(draw, ImVec2(x, text_y), prompts[i], ImGui::IsItemHovered());
        x += w + kPromptGap;
      }
      ImGui::PopFont();
    }
  }
  ImGui::End();
  g_panel = {};
  return clicked;
}

float PanelBottomReserve() {
  // The content region ends kBezel + kFooterPad above the window edge. Without
  // a footer the body needs kInner there; with one, the bar and the bezel gap
  // above it sit between the body and that edge too (see EndPanel).
  if (g_panel.prompts.empty()) {
    return kInner - kFooterPad;
  }
  return kInner + kGap + kFooterPad + g_panel.footer_px;
}

void PanelSubtitle(const char* text) {
  ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.75f, 0.75f, 0.72f, 1.00f));
  ImGui::TextWrapped("%s", text);
  ImGui::PopStyleColor();
}

ImU32 DrawListRow(ImDrawList* draw, ImVec2 low, ImVec2 high, bool selected) {
  if (selected) {
    // Saturated teal at the cursor edge fading to a nearly clear dark teal,
    // with a lit top edge and the triangle cursor drawn so it needs no glyph.
    draw->AddRectFilledMultiColor(low, high, Col(28, 155, 152, 220), Col(12, 90, 90, 40),
                                  Col(12, 90, 90, 40), Col(28, 155, 152, 220));
    draw->AddLine(low, ImVec2(high.x, low.y), Col(120, 240, 235, 90));
    const float cy = (low.y + high.y) * 0.5f;
    draw->AddTriangleFilled(ImVec2(low.x + 8.0f, cy - 6.0f), ImVec2(low.x + 8.0f, cy + 6.0f),
                            ImVec2(low.x + 18.0f, cy), ImGui::GetColorU32(kColorCyanGlow));
    return ImGui::GetColorU32(kColorCyanGlow);
  }
  // The groove under each row: a dark rule over a faint light one.
  draw->AddLine(ImVec2(low.x, high.y - 1.0f), ImVec2(high.x, high.y - 1.0f), Col(0, 0, 0, 170));
  draw->AddLine(ImVec2(low.x, high.y), ImVec2(high.x, high.y), Col(255, 255, 255, 30));
  return ImGui::GetColorU32(ImGuiCol_Text);
}

void SegmentMeter(float fraction, float width, int segments) {
  const float h = 6.0f;
  const float gap = 3.0f;
  ImGui::Dummy(ImVec2(width, h));
  const ImVec2 at = ImGui::GetItemRectMin();
  ImDrawList* draw = ImGui::GetWindowDrawList();
  const float seg = (width - gap * static_cast<float>(segments - 1)) / static_cast<float>(segments);
  fraction = std::clamp(fraction, 0.0f, 1.0f);
  for (int i = 0; i < segments; ++i) {
    const float x = at.x + static_cast<float>(i) * (seg + gap);
    const bool lit = (static_cast<float>(i) + 0.5f) / static_cast<float>(segments) <= fraction;
    draw->AddRectFilled(ImVec2(x, at.y), ImVec2(x + seg, at.y + h),
                        lit ? Col(51, 214, 214, 255) : Col(20, 70, 70, 200));
  }
}

} // namespace mcla::ui

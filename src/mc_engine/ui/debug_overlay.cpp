#include "debug_overlay.h"
#include "game_frame_rate.h"

#include "gpu/performance_card.h"
#include "imgui_theme.h"
#include "mc_engine/hooks/hooks_internal.h"
#include "mc_engine/menus/menu_items.h"
#ifndef REXGLUE_HAS_XEO3_TARGET
#include "native_gfx/nocp/nocp_app.h"
#endif

#include "settings/larecomp_settings.h"
#include <rex/logging/log_category.h>
#include <rex/version.h>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#elif defined(__linux__)
#include <sys/resource.h>
#include <unistd.h>
#endif

#if defined(LARECOMP_HAS_GPU)
#include "gpu/present_schedule.h"
#endif

namespace mcla::ui {

namespace {

// Width of the card's content: the graph runs this wide, the window
// fits around them like the game's GPS card.
constexpr float kContentWidth = 344.0f;
constexpr int64_t kRefresh = performance::kSecond / 4;

// "LABEL ........ VALUE": dim label, value flush right.
void StatRow(const char* label, const char* value) {
  ImGui::TextDisabled("%s", label);
  ImGui::SameLine();
  const float w = ImGui::CalcTextSize(value).x;
  const float right = ImGui::GetCursorStartPos().x + kContentWidth;
  ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), right - w));
  ImGui::TextUnformatted(value);
}

struct ProcessSample {
  int64_t cpu_ns = -1;
  uint64_t resident = 0;
  unsigned logical = 0;
};

ProcessSample ReadProcess() {
  ProcessSample sample;
#if defined(_WIN32)
  const HANDLE process = GetCurrentProcess();
  FILETIME created{}, exited{}, kernel{}, user{};
  if (GetProcessTimes(process, &created, &exited, &kernel, &user)) {
    const auto ns = [](FILETIME t) {
      return ((uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime) * 100;
    };
    sample.cpu_ns = int64_t(ns(kernel) + ns(user));
  }
  sample.logical = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
  PROCESS_MEMORY_COUNTERS memory{};
  if (GetProcessMemoryInfo(process, &memory, sizeof(memory))) {
    sample.resident = memory.WorkingSetSize;
  }
#elif defined(__linux__)
  rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage) == 0) {
    const auto ns = [](timeval t) {
      return int64_t(t.tv_sec) * performance::kSecond + int64_t(t.tv_usec) * 1000;
    };
    sample.cpu_ns = ns(usage.ru_utime) + ns(usage.ru_stime);
  }
  const long logical = sysconf(_SC_NPROCESSORS_ONLN);
  if (logical > 0) {
    sample.logical = static_cast<unsigned>(logical);
  }
  if (FILE* statm = std::fopen("/proc/self/statm", "r")) {
    unsigned long long total_pages = 0, resident_pages = 0;
    const long page_bytes = sysconf(_SC_PAGESIZE);
    if (page_bytes > 0 && std::fscanf(statm, "%llu %llu", &total_pages, &resident_pages) == 2) {
      sample.resident = resident_pages * uint64_t(page_bytes);
    }
    std::fclose(statm);
  }
#endif
  return sample;
}

}  // namespace

struct MclaDebugOverlayDialog::Stats {
  performance::SessionId session = 0;
  performance::Mode mode = performance::Mode::kNative;
  std::vector<performance::Event> events;
  performance::Intervals rendered;
  performance::Intervals fsr;
  performance::DlssRate dlss;
  performance::VideoMemory latest_vram;
  std::deque<performance::GpuFrame> gpu_frames;
  std::vector<float> graph;
  float graph_peak = 0;
  const char* graph_title = "PRESENT INTERVAL";
  game_frame_rate::Window game;
  game_frame_rate::Rate game_rate;

  performance::Mode figures_mode = performance::Mode::kNative;
  performance::Rate rendered_rate;
  performance::Rate shown_rate;
  performance::Slow slow;
  performance::VideoMemory vram;
  size_t gpu_count = 0;
  size_t sampled_graph_count = 0;
  float sampled_graph_peak = 0;
  double gpu_ms = 0;
  double overlay_gpu_ms = 0;
  double pace_latency = 0;
  double pace_step = 0;
  bool pacing = false;
  const char* graph_source = "present";
  ProcessSample process;
  double threads = -1;
  uint64_t draw_ns = 0;
  unsigned draws = 0;
  int64_t refreshed = 0;
  int64_t sampled_qpc = 0;
  int64_t process_at = 0;
  int64_t logged = 0;

  void Refresh(bool log);
  void Log(int64_t now);
};

void MclaDebugOverlayDialog::Stats::Refresh(bool log) {
  if (!performance::Drain(session, events)) {
    rendered.Reset();
    fsr.Reset();
    dlss = {};
    gpu_frames.clear();
  }
  for (const auto& event : events) {
    if (const auto* present = std::get_if<performance::Present>(&event)) {
      if (mode != present->mode) {
        mode = present->mode;
        rendered.Reset();
        fsr.Reset();
        dlss = {};
        gpu_frames.clear();
      }
      if (mode == performance::Mode::kFsr) {
        fsr.Push(present->at);
      }
      if (!present->generated) {
        rendered.Push(present->at);
      }
    } else if (const auto* count = std::get_if<performance::DlssCount>(&event)) {
      dlss.Push(*count);
    } else if (const auto* gpu = std::get_if<performance::GpuFrame>(&event)) {
      gpu_frames.push_back(*gpu);
    } else if (const auto* memory = std::get_if<performance::VideoMemory>(&event)) {
      latest_vram = *memory;
    }
  }

  const int64_t now = performance::NowNs();
#ifndef REXGLUE_HAS_XEO3_TARGET
  if (mcla::native_gfx::nocp::WantNoCommandProcessor()) {
    const uint64_t swaps = mcla::native_gfx::nocp::SwapCount();
    const auto frame = mcla::native_gfx::nocp::GuestFrameStats();
    game_rate = game.Observe(double(now) / 1e6, swaps, frame.frame_time_ms);
  }
#endif
  if (mode == performance::Mode::kFsr) {
    fsr.Graph(now, graph);
    graph_title = "PACER PRESENT INTERVAL";
  } else {
    rendered.Graph(now, graph);
    graph_title = mode == performance::Mode::kDlss ? "RENDERED INTERVAL (DLSS)" : "PRESENT INTERVAL";
  }
  graph_peak = graph.empty() ? 0 : *std::max_element(graph.begin(), graph.end());

  if (refreshed && now - refreshed < kRefresh) {
    return;
  }
  refreshed = now;
#if defined(LARECOMP_HAS_GPU)
  sampled_qpc = log ? gpu::QpcNow() : 0;
#else
  (void)log;
#endif
  figures_mode = mode;
  vram = latest_vram;
  sampled_graph_count = graph.size();
  sampled_graph_peak = graph_peak;
  rendered_rate = rendered.Mean(now);
  slow = rendered.Tail(now);
  shown_rate = {};
  if (mode == performance::Mode::kFsr) {
    shown_rate = fsr.Mean(now);
    graph_source = "pacer";
  } else if (mode == performance::Mode::kDlss) {
    shown_rate = dlss.Read(now);
    graph_source = "rendered";
  } else {
    graph_source = "present";
  }
  while (!gpu_frames.empty() && gpu_frames.front().at <= now - performance::kRateWindow) {
    gpu_frames.pop_front();
  }
  gpu_count = gpu_frames.size();
  gpu_ms = overlay_gpu_ms = 0;
  if (gpu_count) {
    for (const auto& frame : gpu_frames) {
      gpu_ms += double(frame.frame_ns);
      overlay_gpu_ms += double(frame.overlay_ns);
    }
    gpu_ms /= double(gpu_count) * 1e6;
    overlay_gpu_ms /= double(gpu_count) * 1e6;
  }
  pacing = mc::pacing::ReadPerformancePlan(pace_latency, pace_step);

  if (process_at == 0 || now - process_at >= performance::kSecond) {
    const ProcessSample last = process;
    process = ReadProcess();
    threads = -1;
    if (process_at && last.cpu_ns >= 0 && process.cpu_ns >= last.cpu_ns) {
      threads = double(process.cpu_ns - last.cpu_ns) / double(now - process_at);
    }
    process_at = now;
  }
}

void MclaDebugOverlayDialog::Stats::Log(int64_t now) {
  if (now - logged < performance::kSecond) {
    return;
  }
  logged = now;
  const char* source = figures_mode == performance::Mode::kFsr ? "fsr" :
                       figures_mode == performance::Mode::kDlss ? "dlss" : "native";
  const double gpu_share = rendered_rate.mean_ms > 0 ? 100 * gpu_ms / rendered_rate.mean_ms : 0;
  REXLOG_INFO("[performance] sample_ns={} qpc={} mode={} rendered_n={} rendered_from_ns={} "
              "rendered_to_ns={} rendered_fps={:.3f} frame_ms={:.4f} tail_n={} "
              "low_fps={:.3f} p99_ms={:.4f} shown_n={} shown_from_ns={} shown_to_ns={} "
              "shown_fps={:.3f} graph={} graph_n={} graph_peak_ms={:.4f} gpu_n={} "
              "gpu_ms={:.4f} gpu_share={:.2f} overlay_gpu_ms={:.4f} card_cpu_ms={:.4f} "
              "card_draws={} cpu_threads={:.3f} logical={} ram_bytes={} "
              "vram_bytes={} vram_budget_bytes={} latency_ms={:.3f} step_ms={:.3f}",
              refreshed, sampled_qpc, source, rendered_rate.count, rendered_rate.from,
              rendered_rate.to, rendered_rate.fps, rendered_rate.mean_ms, slow.count,
              slow.low_fps, slow.p99_ms, shown_rate.count, shown_rate.from, shown_rate.to,
              shown_rate.fps, graph_source, sampled_graph_count, sampled_graph_peak, gpu_count,
              gpu_ms, gpu_share, overlay_gpu_ms, draws ? double(draw_ns) / draws / 1e6 : 0,
              draws, threads, process.logical, process.resident, vram.used, vram.budget,
              pacing ? pace_latency : 0, pacing ? pace_step : 0);
  draw_ns = 0;
  draws = 0;
}

MclaDebugOverlayDialog::MclaDebugOverlayDialog(rex::ui::IUISystem& ui) : ui_(&ui) {}

MclaDebugOverlayDialog::~MclaDebugOverlayDialog() {
  OnClose();
}

void MclaDebugOverlayDialog::OnOpened() {
  stats_ = std::make_unique<Stats>();
  const int64_t now = performance::NowNs();
  stats_->session = performance::Open();
  stats_->logged = now;
}

void MclaDebugOverlayDialog::OnClose() {
  if (stats_) {
    performance::Close(stats_->session);
    stats_.reset();
  }
}

void MclaDebugOverlayDialog::OnDraw(ImGuiIO& io) {
  const int64_t began = performance::NowNs();
  if (!stats_ || performance::ActiveSession() != stats_->session) {
    OnOpened();
  }
  performance::NoteCardDraw();
  const bool log = larecomp::settings::mcla_performance_card_log.Get();
  Stats& stats = *stats_;
  stats.Refresh(log);
  ImGui::SetNextWindowPos(ImVec2(24.0f, 24.0f), ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowContentSize(ImVec2(kContentWidth, 0.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 4.0f));
  ImGui::PushFont(nullptr, kSmallSize);

  const std::string key = BindText("mcla_telemetry", "F3");
  const Prompt prompts[] = {{"CLOSE", key.c_str(), kPromptBack}};

  bool close = false;
  if (BeginPanel("##mcla_telemetry", "PERFORMANCE", PanelIcon::kInfo,
                 ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoFocusOnAppearing,
                 prompts, 28.0f)) {
    char line[96];
    const bool native = mcla_menu::NativeRendererRuns();
    if (native) {
      if (stats.game_rate.available) {
        std::snprintf(line, sizeof(line), "%.1f FPS / %.2f MS", stats.game_rate.fps, stats.game_rate.frame_ms);
      }
      StatRow("GAME (1 S)", stats.game_rate.available ? line : "--");
    }
    const auto& rendered = stats.rendered_rate;
    if (stats.figures_mode == performance::Mode::kNative) {
      if (rendered.count) {
        std::snprintf(line, sizeof(line), "%.1f FPS / %.2f MS", rendered.fps, rendered.mean_ms);
      }
      StatRow("RENDERED (0.5 S)", rendered.count ? line : "--");
    } else {
      char rendered_text[24] = "--";
      char shown_text[24] = "--";
      if (rendered.count) {
        std::snprintf(rendered_text, sizeof(rendered_text), "%.1f", rendered.fps);
      }
      if (stats.shown_rate.to) {
        std::snprintf(shown_text, sizeof(shown_text), "%.1f", stats.shown_rate.fps);
      }
      std::snprintf(line, sizeof(line), "%s / %s FPS", rendered_text, shown_text);
      StatRow("RENDERED / SHOWN (0.5 S)", line);
      if (rendered.count) {
        std::snprintf(line, sizeof(line), "%.2f MS", rendered.mean_ms);
      }
      StatRow("RENDERED FRAME (0.5 S)", rendered.count ? line : "--");
    }
    if (stats.slow.count) {
      std::snprintf(line, sizeof(line), "%.1f FPS / %.2f MS", stats.slow.low_fps, stats.slow.p99_ms);
    }
    StatRow("1% LOW / P99 (5 S)", stats.slow.count ? line : "--");
    ImGui::Dummy(ImVec2(0.0f, 4.0f));

    const float scale = std::max(10.0f, std::ceil(stats.graph_peak / 5.0f) * 5.0f);
    std::snprintf(line, sizeof(line), "0-%.0f MS", scale);
    StatRow(stats.graph_title, line);
    if (stats.graph.size() >= 2) {
      ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.55f));
      ImGui::PlotLines("##frametimes", stats.graph.data(), static_cast<int>(stats.graph.size()),
                       0, nullptr, 0.0f, scale, ImVec2(kContentWidth, 48.0f));
      ImGui::PopStyleColor();
    } else {
      ImGui::TextDisabled("AWAITING FRAME INTERVALS");
    }
    ImGui::Dummy(ImVec2(0.0f, 4.0f));

    if (stats.gpu_ms > 0 && rendered.mean_ms > 0) {
      std::snprintf(line, sizeof(line), "%.2f MS / %.0f%%", stats.gpu_ms,
                    100.0 * stats.gpu_ms / rendered.mean_ms);
    } else {
      std::snprintf(line, sizeof(line), "--");
    }
    StatRow("GPU FRAME SPAN (0.5 S)", line);
    if (stats.threads >= 0 && stats.process.logical) {
      std::snprintf(line, sizeof(line), "%.1f / %u", stats.threads, stats.process.logical);
    }
    StatRow("CPU THREADS BUSY", stats.threads >= 0 && stats.process.logical ? line : "--");
    if (stats.process.resident) {
      std::snprintf(line, sizeof(line), "%.0f MIB", double(stats.process.resident) / (1 << 20));
    }
    StatRow("PROCESS RAM", stats.process.resident ? line : "--");
    if (stats.vram.budget) {
      std::snprintf(line, sizeof(line), "%.0f / %.0f MIB",
                    double(stats.vram.used) / (1 << 20), double(stats.vram.budget) / (1 << 20));
    }
    StatRow("VIDEO MEMORY", stats.vram.budget ? line : "--");
    if (stats.pacing) {
      std::snprintf(line, sizeof(line), "%.1f / %.2f MS", stats.pace_latency, stats.pace_step);
      StatRow("PACING LATENCY / STEP", line);
    }

    StatRow("RENDERER", native ? "NATIVE" : "XENIA");
    const bool vsync_on =
        larecomp::cvar::GetFlagByName(native ? "mcla_gpu_vsync" : "vsync") == "true";
    StatRow("VSYNC", vsync_on ? "ON" : "OFF");
  }
  close = EndPanel() == 0;
  ImGui::PopFont();
  ImGui::PopStyleVar();

  // The build stamp the SDK's overlay carried, centered near the bottom.
  ImGui::PushFont(nullptr, kSmallSize);
  const ImVec2 text_size = ImGui::CalcTextSize(rex::GetBuildStamp());
  ImGui::SetNextWindowPos(ImVec2((io.DisplaySize.x - text_size.x) * 0.5f,
                                 io.DisplaySize.y - text_size.y - io.DisplaySize.y * 0.03f));
  ImGui::SetNextWindowSize(ImVec2(0, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  ImGui::PushStyleColor(ImGuiCol_Text, rex::ui::ToImVec4(ui_->GetStyle().debug.muted_text));
  if (ImGui::Begin("##mcla_watermark", nullptr,
                   ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                       ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextUnformatted(rex::GetBuildStamp());
  }
  ImGui::End();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar();
  ImGui::PopFont();

  if (log && !close) {
    stats.draw_ns += uint64_t(performance::NowNs() - began);
    ++stats.draws;
    stats.Log(began);
  }

  // The overlay stays in the UI system's table: closing only takes it off the screen, the key shows it again.
  if (close) {
    Close();
  }
}

rex::ui::OverlayConfig DebugOverlayConfig() {
  return {"mcla_telemetry", {rex::VirtualKey::kF3},
          [](rex::ui::IUISystem& ui) -> std::unique_ptr<rex::ui::IDialog> {
            return std::make_unique<MclaDebugOverlayDialog>(ui);
          }};
}

} // namespace mcla::ui

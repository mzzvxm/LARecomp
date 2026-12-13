#include "mc_engine/core/draw_stats.h"
#include <cstring>
#include <cstdint>
#include <cstdio>

static bool enabled;
bool TimingLogEnabled() { return enabled; }
int main(int argc, char** argv) {
  if (argc != 2) return 1;
  enabled = std::strcmp(argv[1], "on") == 0;
  mcla::draw_stats::RecordDraw(5);
  mcla::draw_stats::RecordDraw(0);
  mcla::draw_stats::RecordDraw(17);
  mcla::draw_stats::RecordDraw(UINT32_MAX);
  const auto draws = mcla::draw_stats::g_draw_calls.exchange(0);
  const auto vertices = mcla::draw_stats::g_vertices.exchange(0);
  if (draws != (enabled ? 4u : 0u) || vertices != (enabled ? (uint64_t(UINT32_MAX) + 22) : 0u)) return 2;
  // An always-on counter must disagree when logging is disabled.
  const uint64_t wrong_draws = 4, wrong_vertices = uint64_t(UINT32_MAX) + 22;
  if (!enabled && wrong_draws == draws && wrong_vertices == vertices) return 3;
  mcla::draw_stats::RecordDraw(4);
  if (mcla::draw_stats::g_draw_calls.load() != (enabled ? 1u : 0u)) return 4;
  if (mcla::draw_stats::g_vertices.load() != (enabled ? 4u : 0u)) return 5;
  return 0;
}

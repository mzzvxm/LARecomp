#pragma once

#include <cstdint>
#include <memory>

namespace plume {
struct RenderCommandList;
struct RenderTexture;
}

namespace mcla::gpu::metal_frame_log {

struct State;
struct PresentState;
struct CopyState;
using Token = std::shared_ptr<State>;
using PresentToken = std::shared_ptr<PresentState>;
using CopyToken = std::shared_ptr<CopyState>;

// The token accompanies the work across the render and present threads. Its
// callbacks own it until Metal has finished using it.
Token Begin();
void Command(const Token& frame, plume::RenderCommandList* list);
void Close(const Token& frame);
// Creation counts are cumulative session snapshots; the CSV sink turns them
// into deltas only when it writes a displayed frame.
void FinishCpu(const Token& frame, uint64_t id, double frame_ms, double work_ms,
               bool resize, uint64_t shaders,
               uint64_t graphics, uint64_t compute);
PresentToken PreparePresent(const Token& frame, plume::RenderTexture* drawable,
                            bool generated, const CopyToken& copy, uint32_t width, uint32_t height);
void CompletePresent(const PresentToken& present, bool accepted);
CopyToken TrackCopy(plume::RenderCommandList* list);

}  // namespace mcla::gpu::metal_frame_log

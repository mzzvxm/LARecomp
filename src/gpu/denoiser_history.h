#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace mcla::gpu::denoiser_history {

enum class Mode { kSkip, kContinue, kRestart, kClearAndRestart };
enum class Availability { kUsable, kSkipped, kHeld, kMissingGuides };

// The lowest set invalidation wins for the primary diagnostic. Held is diagnostic only.
enum class Cause : uint32_t {
  kNone = 0,
  kDiscarded = 1u << 0,
  kFirstUse = 1u << 1,
  kBackend = 1u << 2,
  kRoute = 1u << 3,
  kLayout = 1u << 4,
  kGrid = 1u << 5,
  kOrigin = 1u << 6,
  kRecordFailed = 1u << 7,
  kRequestedCut = 1u << 8,
  kTeleport = 1u << 9,
  kCameraCut = 1u << 10,
  kView = 1u << 11,
  kPause = 1u << 12,
  kResume = 1u << 13,
  kRect = 1u << 14,
  kScene = 1u << 15,
  kMesh = 1u << 16,
  kRelight = 1u << 17,
  kMissingGuides = 1u << 18,
  kHeld = 1u << 19,
  kGap = 1u << 20,
};

constexpr Cause operator|(Cause a, Cause b) { return Cause(uint32_t(a) | uint32_t(b)); }
constexpr Cause& operator|=(Cause& a, Cause b) { return a = a | b; }
constexpr bool HasCause(Cause mask, Cause cause) { return (uint32_t(mask) & uint32_t(cause)) != 0; }

std::string_view Name(Mode mode);
std::string_view Name(Cause cause);
std::string Describe(Cause causes);

struct StreamKey {
  uint64_t effect = 0;
  uint64_t instance = 0;  // Stable identity of a local light or other independent effect instance.
};

struct Configuration {
  uint64_t backend = 0;
  uint64_t route = 0;
  uint64_t view = 0;
  uint64_t layout = 0;
  std::array<uint32_t, 2> resource_size{};
  std::array<uint32_t, 2> rect_size{};
  std::array<uint32_t, 2> input_origin{};
  std::array<uint32_t, 2> output_origin{};
};

struct FrameFacts {
  // The source's frame ID, which advances by one for adjacent usable frames.
  uint64_t id = 0;
  Configuration config;
  Availability availability = Availability::kUsable;
  bool paused = false;
  // One-shot renderer events such as a matched cut, a teleport or a relight.
  Cause invalidations = Cause::kNone;
};

enum class Completion {
  kSubmitted,
  kSkipped,       // The caller skipped before attempting to record the denoiser.
  kRecordFailed,  // The denoiser may have accepted settings before recording failed.
  kDiscarded,     // Recorded commands never submitted. Replace the instance and restore or replace its caller planes.
};

class Stream;

struct Decision {
  Mode mode = Mode::kSkip;
  Cause primary = Cause::kNone;
  Cause causes = Cause::kNone;
  bool new_instance = false;
  bool awaiting_acknowledgement = false;
  std::optional<uint64_t> last_submitted;

 private:
  friend class Stream;
  const Stream* owner_ = nullptr;
  uint64_t ticket_ = 0;
};

// Own one stream for each effect instance whose history is shared across frames.
// Supply facts even when the effect is unavailable, including its actual route
// and view. A pause view can be usable, and held frames never advance history.
class Stream {
 public:
  explicit Stream(StreamKey key) : key_(key) {}
  Stream(const Stream&) = delete;
  Stream& operator=(const Stream&) = delete;

  StreamKey key() const { return key_; }
  std::optional<uint64_t> last_submitted() const;

  // While a decision awaits completion, Prepare still observes facts and returns
  // a skip with awaiting_acknowledgement set. New causes apply to a later decision.
  [[nodiscard]] Decision Prepare(const FrameFacts& frame);
  // Report submission when the list containing the work executes, including a
  // batch flush. Keep its resources alive through the fence in the caller.
  // A skipped, failed or discarded list leaves the restart pending.
  [[nodiscard]] bool Complete(const Decision& decision, Completion completion);

 private:
  struct Accepted {
    uint64_t id;
    Configuration config;
  };
  struct Pending {
    Accepted frame;
    uint64_t ticket;
    Cause causes;
  };
  StreamKey key_;
  std::optional<Accepted> last_;
  std::optional<Pending> pending_;
  std::optional<bool> paused_;
  Cause causes_ = Cause::kNone;
  uint64_t next_ticket_ = 1;
};

}  // namespace mcla::gpu::denoiser_history

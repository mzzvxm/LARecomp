#include "variant_constants_upload.h"

#include <array>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <vector>

namespace {

namespace chain = larecomp::shaderpack::chain;
namespace sp = larecomp::shaderpack;
using Shared = std::array<uint8_t, chain::kSharedConstantsBytes>;
constexpr uint32_t kCapacity = chain::MaxConstantsBytes() - sizeof(Shared);
using Tail = std::array<uint8_t, kCapacity>;

struct Span {
  uint8_t* cpu = nullptr;
  uint64_t offset = 0;
  uint64_t size = 0;
  uint64_t device_address = 0;
  uint64_t id = 0;
  explicit operator bool() const { return id != 0; }
};
using Candidate = mcla::gpu::VariantConstantsUpload<Shared, Span>;
using Result = Candidate::Result;

// The baseline's scratch entry, probe order and full-capacity victim assignment.
class Legacy {
 public:
  void ForgetSpans() {
    for (Entry& entry : entries_) {
      entry.span = {};
    }
  }

  template <typename Fill, typename Allocate>
  Result Upload(uint32_t features, const chain::ConstantsLayout& layout, const Shared& shared,
                Span& out, Fill fill, Allocate allocate) {
    if (layout.count == 0) {
      return Result::kReused;
    }
    Entry scratch;
    scratch.features = features;
    scratch.tail_bytes = layout.total_bytes - sizeof(Shared);
    for (uint32_t i = 0; i < layout.count; ++i) {
      const auto& window = layout.windows[i];
      fill(window, scratch.tail.data() + (window.offset - sizeof(Shared)));
    }
    for (const Entry& entry : entries_) {
      if (entry.span && entry.features == features &&
          std::memcmp(&entry.shared, &shared, sizeof(shared)) == 0 &&
          std::memcmp(entry.tail.data(), scratch.tail.data(), scratch.tail_bytes) == 0) {
        out = entry.span;
        return Result::kReused;
      }
    }
    const Span span = allocate(layout.total_bytes);
    if (!span) {
      return Result::kFailed;
    }
    std::memcpy(span.cpu, &shared, sizeof(shared));
    std::memcpy(span.cpu + sizeof(shared), scratch.tail.data(), scratch.tail_bytes);
    Entry& entry = entries_[next_++ % entries_.size()];
    entry.features = features;
    entry.tail_bytes = scratch.tail_bytes;
    entry.shared = shared;
    entry.tail = scratch.tail;
    entry.span = span;
    out = span;
    return Result::kUploaded;
  }

 private:
  struct Entry {
    uint32_t features = 0;
    uint32_t tail_bytes = 0;
    Shared shared{};
    Tail tail{};
    Span span{};
  };
  std::array<Entry, 4> entries_{};
  uint32_t next_ = 0;
};

using FillTrace = std::vector<std::array<uint32_t, 3>>;

struct Arena {
  static constexpr uint32_t kStride = (chain::MaxConstantsBytes() + 255) & ~255u;
  static constexpr uint32_t kSlots = 128;
  static constexpr uint8_t kPoison = 0xcd;

  Span Allocate(uint32_t size) {
    ++attempts;
    if (refuse) {
      return {};
    }
    const uint64_t offset = (uploads++ % kSlots) * kStride;
    return {bytes.data() + offset, offset, size, 0x80000000 + offset, uploads};
  }

  std::vector<uint8_t> bytes = std::vector<uint8_t>(kStride * kSlots, kPoison);
  uint64_t attempts = 0;
  uint64_t uploads = 0;
  bool refuse = false;
};

struct Draw {
  uint32_t word;
  chain::ConstantsLayout layout = chain::LayoutConstants(chain::FeaturesOf(word));
  Shared shared{};
  Tail contents{};
  bool refuse = false;
};

unsigned checks = 0;
void Check(bool condition, const char* message) {
  ++checks;
  if (!condition) {
    std::fprintf(stderr, "FAIL %s\n", message);
    std::exit(1);
  }
}

// Keep the producer out of the upload functions' code generation, as with the
// renderer's block writers. The fixture supplies opaque, deterministic bytes.
[[gnu::noinline]] void FillBlock(const chain::ConstantsWindow& window, uint8_t* out, const Tail& contents) {
  std::memcpy(out, contents.data() + (window.offset - sizeof(Shared)), window.bytes);
}

class Comparison {
 public:
  Span Compare(const Draw& draw, Result expected) {
    Span new_span{nullptr, 0x100, sizeof(Shared), 0x1000, 0xffff};
    Span old_span = new_span;
    old_arena_.refuse = new_arena_.refuse = draw.refuse;
    const uint64_t attempts = new_arena_.attempts;
    FillTrace old_trace;
    FillTrace new_trace;
    const auto invoke = [&](auto& memo, Arena& arena, Span& span, FillTrace& trace) {
      return memo.Upload(
          chain::FeaturesOf(draw.word), draw.layout, draw.shared, span,
          [&](const auto& window, uint8_t* out) {
            trace.push_back({window.feature, window.offset, window.bytes});
            FillBlock(window, out, draw.contents);
          },
          [&](uint32_t size) { return arena.Allocate(size); });
    };
    const Result old_result = invoke(legacy_, old_arena_, old_span, old_trace);
    const Result result = invoke(candidate_, new_arena_, new_span, new_trace);
    Check(old_result == expected, "reference outcome");
    Check(result == expected, "cache or allocation outcome");
    Check(old_trace == new_trace && new_trace.size() == draw.layout.count, "fill order and count");
    Check(old_arena_.attempts == new_arena_.attempts &&
              new_arena_.attempts - attempts == uint64_t(expected != Result::kReused),
          "allocation attempts");
    Check(old_span.id == new_span.id && old_span.offset == new_span.offset &&
              old_span.size == new_span.size && old_span.device_address == new_span.device_address,
          "chosen span and length");
    Check(old_arena_.bytes == new_arena_.bytes, "upload bytes or bytes beyond allocation");
    return new_span;
  }

  void ForgetSpans() {
    legacy_.ForgetSpans();
    candidate_.ForgetSpans();
  }

  void ChangeMappedByte(const Span& span) {
    Check(span.cpu && span.size > sizeof(Shared), "mapped byte witness");
    old_arena_.bytes[span.offset + sizeof(Shared)] ^= 1;
    new_arena_.bytes[span.offset + sizeof(Shared)] ^= 1;
  }

 private:
  Legacy legacy_;
  Candidate candidate_;
  Arena old_arena_;
  Arena new_arena_;
};

Draw MakeDraw(uint32_t word) {
  Draw draw{word};
  for (uint32_t i = 0; i < draw.shared.size(); ++i) {
    draw.shared[i] = uint8_t(13 + i * 73);
  }
  for (uint32_t i = 0; i < draw.contents.size(); ++i) {
    draw.contents[i] = uint8_t(91 + i * 47);
  }
  return draw;
}

void TestCombinations() {
  uint32_t pixel = chain::FeaturesOfStage(UINT32_MAX, chain::Stage::kPixel);
  uint32_t feature_sets = 0;
  uint32_t words = 0;
  for (uint32_t set = pixel; set != 0; set = (set - 1) & pixel) {
    if (uint32_t(std::popcount(set)) > chain::kMaxStagesPerShader || !chain::CanCompose(set)) {
      continue;
    }
    ++feature_sets;
    for (uint32_t spec = 0; spec <= uint32_t(chain::HasTwin(set)); ++spec) {
      ++words;
      Comparison compare;
      Draw draw = MakeDraw(chain::Word(set, spec));
      if (draw.layout.count == 0) {
        compare.Compare(draw, Result::kReused);
        continue;
      }
      const Span first = compare.Compare(draw, Result::kUploaded);
      Check(compare.Compare(draw, Result::kReused).id == first.id, "repeated variant");
      const uint32_t last = draw.layout.total_bytes - sizeof(Shared) - 1;
      draw.contents[last] ^= 1;
      const Span changed = compare.Compare(draw, Result::kUploaded);
      Check(compare.Compare(draw, Result::kReused).id == changed.id, "last active byte retained");
      draw.contents[last] ^= 1;
      if (last + 1 < kCapacity) {
        draw.contents[last + 1] ^= 1;
      }
      Check(compare.Compare(draw, Result::kReused).id == first.id, "inactive byte ignored");
      if (chain::HasTwin(set)) {
        draw.word ^= 1;
        Check(compare.Compare(draw, Result::kReused).id == first.id, "spec bit does not change memo key");
      }
      compare.ChangeMappedByte(first);
      Check(compare.Compare(draw, Result::kReused).id == first.id, "CPU snapshot owns comparisons");
      compare.ChangeMappedByte(first);
      draw.shared.back() ^= 1;
      compare.Compare(draw, Result::kUploaded);
    }
  }
  std::printf("PASS %u pixel feature sets, %u words including spec twins\n", feature_sets, words);
}

void TestVictims() {
  Comparison compare;
  const Draw wide = MakeDraw(chain::Word(chain::FeatureBit(sp::kFeatureHeadlight) |
                                        chain::FeatureBit(sp::kFeatureGBuffer)));
  const Draw narrow = MakeDraw(chain::SoloWord(sp::kFeatureUiSharp));
  const Draw same_size = MakeDraw(chain::SoloWord(sp::kFeatureShadowFilter));
  const Draw medium = MakeDraw(chain::SoloWord(sp::kFeatureCarSelfRefl));
  const Draw normal = MakeDraw(chain::SoloWord(sp::kFeatureGBuffer));
  const Draw no_tail = MakeDraw(chain::SoloWord(sp::kFeatureBloomGauss));
  compare.Compare(wide, Result::kUploaded);       // 0
  compare.Compare(narrow, Result::kUploaded);     // 1
  compare.Compare(same_size, Result::kUploaded);  // 2, equal bytes and size, different features
  compare.Compare(medium, Result::kUploaded);     // 3
  compare.Compare(wide, Result::kReused);         // hit before wrap must not advance the victim
  compare.Compare(no_tail, Result::kReused);
  Draw refused = normal;
  refused.refuse = true;
  compare.Compare(refused, Result::kFailed);
  compare.Compare(wide, Result::kReused);         // failed miss leaves all four entries live
  compare.Compare(normal, Result::kUploaded);     // 0
  compare.Compare(narrow, Result::kReused);
  compare.Compare(wide, Result::kUploaded);       // 1
  compare.Compare(narrow, Result::kUploaded);     // 2
  compare.Compare(same_size, Result::kUploaded);  // 3
  compare.Compare(medium, Result::kUploaded);     // 0
  compare.Compare(normal, Result::kUploaded);     // 1
  compare.ForgetSpans();                          // EndFrame + BeginFrame
  compare.ForgetSpans();
  compare.Compare(refused, Result::kFailed);       // identical draw still needs a new span
  compare.Compare(normal, Result::kUploaded);     // 2
  compare.Compare(wide, Result::kUploaded);       // 3
  compare.Compare(narrow, Result::kUploaded);     // 0
  compare.Compare(same_size, Result::kUploaded);  // 1
  compare.Compare(medium, Result::kUploaded);     // 2
  compare.Compare(wide, Result::kReused);
  compare.Compare(normal, Result::kUploaded);     // 3
}

void TestPadding() {
  Comparison compare;
  Draw draw = MakeDraw(chain::Word(chain::FeatureBit(sp::kFeatureCarSelfRefl) |
                                  chain::FeatureBit(sp::kFeatureGBuffer)));
  // Synthetic layout with leading, internal and trailing gaps. Current
  // production layouts are dense. The old scratch made every gap zero.
  draw.layout.windows[0].offset += 16;
  draw.layout.windows[1].offset += 32;
  draw.layout.total_bytes += 48;
  compare.Compare(draw, Result::kUploaded);
  draw.contents[0] ^= 1;
  draw.contents[draw.layout.windows[1].offset - sizeof(Shared) - 1] ^= 1;
  draw.contents[draw.layout.total_bytes - sizeof(Shared) - 1] ^= 1;
  compare.Compare(draw, Result::kReused);
  draw.contents[draw.layout.windows[1].offset - sizeof(Shared)] ^= 1;
  compare.Compare(draw, Result::kUploaded);
  compare.Compare(draw, Result::kReused);
}

template <typename Memo>
[[gnu::noinline]] Result Upload(Memo& memo, Arena& arena, const Draw& draw, Span& out) {
  return memo.Upload(
      chain::FeaturesOf(draw.word), draw.layout, draw.shared, out,
      [&](const auto& window, uint8_t* dst) { FillBlock(window, dst, draw.contents); },
      [&](uint32_t size) { return arena.Allocate(size); });
}

template <typename Memo, bool Hits>
double Time(Draw draw) {
  Memo memo;
  Arena arena;
  Span out;
  Check(Upload(memo, arena, draw, out) == Result::kUploaded, "benchmark seed");
  constexpr uint32_t kWarmup = 4096;
  constexpr uint32_t kCalls = 120'000;
  uint64_t sum = 0;
  const auto once = [&](uint32_t i) {
    if constexpr (!Hits) {
      std::memcpy(draw.shared.data() + draw.shared.size() - sizeof(i), &i, sizeof(i));
    }
    const Result result = Upload(memo, arena, draw, out);
    sum += out.id + uint64_t(result);
  };
  for (uint32_t i = 0; i < kWarmup; ++i) {
    once(i);
  }
  const auto begin = std::chrono::steady_clock::now();
  for (uint32_t i = kWarmup; i < kWarmup + kCalls; ++i) {
    once(i);
  }
  const auto elapsed = std::chrono::steady_clock::now() - begin;
  constexpr uint64_t kTotal = kWarmup + kCalls;
  const uint64_t expected = Hits ? kTotal : kTotal * (kTotal + 5) / 2;
  Check(sum == expected && arena.attempts == (Hits ? 1 : kTotal + 1), "benchmark hit/miss mix");
  return std::chrono::duration<double, std::nano>(elapsed).count() / kCalls;
}

template <bool Hits>
void BenchCase(uint32_t features, unsigned repeats) {
  const Draw draw = MakeDraw(chain::Word(features));
  for (unsigned i = 0; i < repeats; ++i) {
    double before;
    double after;
    if (i % 2 == 0) {
      before = Time<Legacy, Hits>(draw);
      after = Time<Candidate, Hits>(draw);
    } else {
      after = Time<Candidate, Hits>(draw);
      before = Time<Legacy, Hits>(draw);
    }
    std::printf("%u,%s,%u,%.3f,%.3f,%.3f\n", draw.layout.total_bytes - uint32_t(sizeof(Shared)),
                Hits ? "hit" : "miss", i + 1, before, after, before - after);
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--bench") {
    const uint32_t headlight = chain::FeatureBit(sp::kFeatureHeadlight);
    const uint32_t gbuffer = chain::FeatureBit(sp::kFeatureGBuffer);
    const uint32_t car = chain::FeatureBit(sp::kFeatureCarSelfRefl);
    constexpr unsigned kRepeats = 12;
    std::puts("tail_bytes,outcome,pair,legacy_ns,candidate_ns,saving_ns");
    for (uint32_t set : {chain::FeatureBit(sp::kFeatureUiSharp), gbuffer, car, car | gbuffer,
                         headlight, headlight | gbuffer}) {
      BenchCase<true>(set, kRepeats);
      BenchCase<false>(set, kRepeats);
    }
    return 0;
  }
  TestCombinations();
  TestVictims();
  TestPadding();
  std::printf("PASS %u checks\n", checks);
}

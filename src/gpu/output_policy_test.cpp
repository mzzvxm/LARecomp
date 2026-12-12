#include "output_policy.h"

#include <initializer_list>

using namespace mcla::gpu;
using enum PresentOutput;

static_assert(SdrTransportEligible(true, true, "auto"));
static_assert(!SdrTransportEligible(false, true, "auto"));
static_assert(!SdrTransportEligible(true, false, "auto"));
static_assert(!SdrTransportEligible(true, true, "legacy"));

static_assert(SelectPresentOutput(true, false, false, false, 0) == kNativeHdr);
static_assert(SelectPresentOutput(true, true, true, false, 0) == kNativeHdr);
static_assert(SelectPresentOutput(false, false, true, false, 80) == kSdr);
static_assert(SelectPresentOutput(false, false, true, true, 280) == kSdr);
static_assert(SelectPresentOutput(false, true, false, false, 0) == kSdr);
static_assert(SelectPresentOutput(false, true, false, true, 280) == kSdr);
static_assert(SelectPresentOutput(false, true, true, false, 0) == kSdrRgb10);
static_assert(SelectPresentOutput(false, true, true, true, 280) == kSdrPaperWhite);
static_assert(SelectPresentOutput(false, true, true, true, 0) == kSdr);
static_assert(SelectPresentOutput(false, true, true, true, 10001) == kSdr);

static_assert(UsesSdrTransport(kSdrRgb10) && UsesSdrTransport(kSdrPaperWhite));
static_assert(!UsesSdrTransport(kSdr) && !UsesSdrTransport(kNativeHdr));
constexpr bool CheckParkRefusal() {
  for (const auto previous : {kSdr, kSdrRgb10, kSdrPaperWhite, kNativeHdr}) {
    for (const auto desired : {kSdr, kSdrRgb10, kSdrPaperWhite, kNativeHdr}) {
      const bool transport = previous == kSdrRgb10 || previous == kSdrPaperWhite ||
                             desired == kSdrRgb10 || desired == kSdrPaperWhite;
      if (RecordParkRefusal(previous, desired) != transport) return false;
    }
  }
  return true;
}
static_assert(CheckParkRefusal());
static_assert(!UsesHdr10(kSdrRgb10) && !UsesHdr10(kSdr));
static_assert(UsesHdr10(kSdrPaperWhite) && UsesHdr10(kNativeHdr));
static_assert(!UsesNativeHdr(kSdrRgb10) && !UsesNativeHdr(kSdrPaperWhite));
static_assert(UsesNativeHdr(kNativeHdr));
static_assert(!SharesHdr10SwapChain(kNativeHdr, kNativeHdr));
static_assert(SharesHdr10SwapChain(kNativeHdr, kSdrPaperWhite));
static_assert(SharesHdr10SwapChain(kSdrPaperWhite, kNativeHdr));
static_assert(!SharesHdr10SwapChain(kSdr, kSdrRgb10));
static_assert(!SharesHdr10SwapChain(kSdrRgb10, kSdrPaperWhite));
static_assert(!SharesHdr10SwapChain(kSdrPaperWhite, kSdrRgb10));

// The no-ramp pass writes the BGRA8 code as normalized RGB10. Rounding it back
// to an 8-bit SDR code is lossless at every input level.
constexpr bool CheckSdrCodes() {
  for (int code = 0; code <= 255; ++code) {
    const int rgb10 = int((float(code) / 255.0f) * 1023.0f + 0.5f);
    const int round_trip = int((float(rgb10) / 1023.0f) * 255.0f + 0.5f);
    if (round_trip != code) {
      return false;
    }
  }
  return true;
}
static_assert(CheckSdrCodes());

int main() {}

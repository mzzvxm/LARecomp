#include <cstdint>
#include <cstdio>
#include <initializer_list>

namespace plume {
enum class RenderFormat { R16_FLOAT, R32_FLOAT, R16G16B16A16_FLOAT };
enum RenderTextureFlag { RENDER_TARGET = 1 };
struct RenderTextureDesc {
  uint32_t width, height;
  RenderFormat format;
  static RenderTextureDesc Texture2D(uint32_t w, uint32_t h, int, RenderFormat f, RenderTextureFlag) {
    return {w, h, f};
  }
};
}  // namespace plume

struct HostImage {
  bool texture = false;
  uint32_t width = 0, height = 0;
  plume::RenderFormat format = plume::RenderFormat::R16_FLOAT;
  uint64_t alias_bytes = 0;
};

namespace screen {
constexpr int kColourPreLevels = 3;
namespace extract {
struct Frame {
  uint32_t traced[2];
  uint32_t level[2][2];
};
}  // namespace extract
}  // namespace screen

constexpr auto kGiFormat = plume::RenderFormat::R16G16B16A16_FLOAT;

struct FakeScreen {
  bool EnsureColourPre(const uint32_t (*)[2], plume::RenderFormat) { return true; }
  void ReleaseDepthHistory() {}
  bool EnsureDepthHistory(uint32_t, uint32_t) { return true; }
};

struct FakePasses {
  int textures = 0, pairs = 0;
  bool alias_available = true;
  bool EnsureImage(HostImage& image, uint32_t w, uint32_t h, plume::RenderFormat format, const char*) {
    if (image.texture && !image.alias_bytes && image.width == w && image.height == h && image.format == format) return true;
    image = {true, w, h, format, 0};
    ++textures;
    return true;
  }
  void ReleaseImage(HostImage& image) { image = {}; }
  bool EnsureAliasedTargets(HostImage& a, plume::RenderTextureDesc ad, const char*, HostImage& b,
                            plume::RenderTextureDesc bd, const char*) {
    const auto matches = [](const HostImage& i, plume::RenderTextureDesc d) {
      return i.texture && i.alias_bytes && i.width == d.width && i.height == d.height && i.format == d.format;
    };
    if (matches(a, ad) && matches(b, bd)) return true;
    if (!alias_available) return false;
    a = {true, ad.width, ad.height, ad.format, 1};
    b = {true, bd.width, bd.height, bd.format, 1};
    textures += 2;
    ++pairs;
    return true;
  }
};

class AmbientOcclusion {
 public:
  struct Plan {
    struct { bool quarter = true; unsigned view = 0; } gi;
    uint32_t ao[2] = {640, 360}, contact_size[2] = {1280, 720};
    unsigned view = 0;
    bool alias = true, split = true;
    bool SharedGi() const { return false; }
    bool SplitContact() const { return split; }
  };
  FakePasses* passes_;
  FakeScreen* screen_;
  HostImage gi_, gi_dn_, gi_hist_[2], gi_depth_[2], gi_depth_mip_[2], gi_normal_, gi_weight_, contact_raw_, raw_;
  struct { bool valid = true; } quarter_history_;
  bool CanAliasGiContact(const Plan& p) const { return p.alias; }
  screen::extract::Frame GiFrame(const Plan& p) const {
    const uint32_t w = p.gi.quarter ? p.ao[0] / 2 : p.ao[0];
    const uint32_t h = p.gi.quarter ? p.ao[1] / 2 : p.ao[1];
    return {{w, h}, {{w / 2, h / 2}, {w / 4, h / 4}}};
  }
  bool EnsureGiImages(const Plan& plan);
};

#include "ao_gi_images_test_body.inc"

int main() {
  int failures = 0;
  auto check = [&](bool ok, const char* message) {
    if (!ok) { std::printf("FAIL: %s\n", message); ++failures; }
  };
  FakePasses passes;
  FakeScreen screen;
  AmbientOcclusion ao{&passes, &screen};
  AmbientOcclusion::Plan plan;
  check(ao.EnsureGiImages(plan), "initial plan succeeds");
  check(passes.pairs == 1, "initial plan makes one pair");
  int textures = passes.textures;
  check(ao.EnsureGiImages(plan), "unchanged plan succeeds");
  check(passes.pairs == 1 && passes.textures == textures, "unchanged plan makes no textures");

  plan.ao[0] = 800;
  check(ao.EnsureGiImages(plan), "resized plan succeeds");
  check(passes.pairs == 2, "resize makes one pair");
  textures = passes.textures;
  check(ao.EnsureGiImages(plan) && passes.textures == textures, "resized plan remains stable");

  ao.contact_raw_.format = plume::RenderFormat::R32_FLOAT;
  check(ao.EnsureGiImages(plan) && passes.pairs == 3, "format mismatch makes one pair");
  textures = passes.textures;
  check(ao.EnsureGiImages(plan) && passes.textures == textures, "format replacement remains stable");

  plan.alias = false;
  check(ao.EnsureGiImages(plan) && !ao.gi_.alias_bytes, "disabled alias uses standalone image");
  plan.alias = true;
  check(ao.EnsureGiImages(plan) && passes.pairs == 4, "re-enabled alias makes one pair");
  textures = passes.textures;
  check(ao.EnsureGiImages(plan) && passes.textures == textures, "re-enabled plan remains stable");

  plan.ao[1] = 400;
  passes.alias_available = false;
  check(ao.EnsureGiImages(plan) && !ao.gi_.alias_bytes, "allocation failure falls back to standalone image");
  textures = passes.textures;
  check(ao.EnsureGiImages(plan) && passes.textures == textures, "fallback remains stable during backoff");
  passes.alias_available = true;
  check(ao.EnsureGiImages(plan) && passes.pairs == 5, "retry makes one pair");
  std::printf("%s: GI image preparation\n", failures ? "FAIL" : "PASS");
  return failures ? 1 : 0;
}

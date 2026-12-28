#pragma once
// Wheel brands a mod adds to the garage's RIMS shop.
//
// The shop is data: tune/ui/garage/elements/Rim.sc.xml holds one state per
// brand and one child state per wheel, and each wheel names its place in the
// rim catalog (`index`). That place depends on every wheel list installed, so a
// mod cannot write it. It ships <mod>/rim_shop.txt instead:
//
//   # comment
//   brand juiced2 2           id of the brand, manufacturer id of its logo
//   logo art.png              optional: the brand's own logo, a picture beside
//                             this file. It is added to the garage movie and
//                             the id above is not used
//   rim whl_am_j2_bbs_lm 4560 BBS LM
//                             wheel, price and, optional, the name to show
//
// and the states are written here, with the indices the game will have. An
// older form of the logo line names a bitmap of the movie before the picture;
// the bitmap is ignored, since two mods would ask for the same one.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace larecomp::rim_shop {

// The movie is copied while adding frames. Bound both the file and the
// expanded segments before allocating either one. Decode in 64 bits because
// the resource size fields can describe more than 4 GiB.
inline constexpr uint64_t kMaxMovieBytes = 64ull << 20;
inline bool FitsMovie(uint32_t flags) {
    const auto segment = [](uint32_t bits) {
        return uint64_t(bits & 0x7FFu) << (((bits >> 11) & 15u) + 8);
    };
    const uint64_t header = segment(flags);
    return header && header + segment(flags >> 15) <= kMaxMovieBytes;
}

struct Wheel {
    std::string name;
    uint32_t price = 0;
    std::string label;  // the name to show, UTF-8; empty when the file has none
};

struct Brand {
    std::string id;
    uint32_t manufacturer = 0;
    std::vector<Wheel> wheels;
    std::string mod_name;
    std::filesystem::path logo;  // empty: the movie's art of `manufacturer`
};

constexpr const char* kShopFile = "rim_shop.txt";
constexpr const char* kShopMenuPath = "tune/ui/garage/elements/Rim.sc.xml";
constexpr const char* kShopTabsPath = "tune/ui/garage/Wheels.sc.xml";
constexpr const char* kShopMoviePath = "resources/ui/garage/garage.xsf";

// Appends the brands of one rim_shop.txt. Lines it cannot read are named in
// `errors`.
void Parse(const std::filesystem::path& file, const std::string& mod_name,
           std::vector<Brand>& brands, std::vector<std::string>& errors);

// Adds the brands to the two shop files. A wheel absent from `catalog` is left
// out and named in `errors`. Two brands of the same id each get their own tab.
// Returns the number of wheels listed; 0 leaves both texts untouched.
size_t Merge(const std::vector<Brand>& brands, const std::vector<std::string>& catalog,
             std::string& menu, std::string& tabs, std::vector<std::string>& errors);

// Rows the longest brand needs. The garage movie draws 70 until grown.
void SetRows(uint32_t rows);
uint32_t Rows();

// Brands in the shop, the game's and the mods'. 0 while no mod adds one.
void SetTabs(uint32_t tabs);
uint32_t Tabs();

}  // namespace larecomp::rim_shop

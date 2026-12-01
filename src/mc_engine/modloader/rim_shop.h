#pragma once
// Wheel brands a mod adds to the garage's RIMS shop.
//
// The shop is data: tune/ui/garage/elements/Rim.sc.xml holds one state per
// brand and one child state per wheel, and each wheel names its place in the
// rim catalog (`index`). That place depends on every wheel list installed, so a
// mod cannot write it. It ships <mod>/rim_shop.txt instead:
//
//   # comment
//   brand juiced2 2           id of the state, manufacturer id of the logo
//   logo garage_0948 art.png  optional: the garage movie's bitmap to write the
//                             brand's art over, and the picture beside this file
//   rim whl_am_j2_bbs_lm 4560 catalog name, price
//
// and the states are written here, with the indices the game will have.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace larecomp::rim_shop {

struct Wheel {
    std::string name;
    uint32_t price = 0;
};

struct Brand {
    std::string id;
    uint32_t manufacturer = 0;
    std::vector<Wheel> wheels;
    std::string mod_name;
    std::string logo_texture;     // empty: the brand keeps the movie's art
    std::filesystem::path logo;   // the picture written over it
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
// out and named in `errors`. Returns the number of wheels listed; 0 leaves both
// texts untouched.
size_t Merge(const std::vector<Brand>& brands, const std::vector<std::string>& catalog,
             std::string& menu, std::string& tabs, std::vector<std::string>& errors);

// Rows the longest brand needs. The garage movie draws 70 until grown.
void SetRows(uint32_t rows);
uint32_t Rows();

}  // namespace larecomp::rim_shop

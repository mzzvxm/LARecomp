"""Run the paint-shop commands against a fake garage and string table."""
from pathlib import Path
import subprocess
import sys
import tempfile

source = Path(__file__).with_name("carbon_parts.cpp").read_text(encoding="utf8")
code = """
#include <cassert>
#include <cstdint>
#include <map>
#include <string>
#define LARECOMP_APP_INFO(...)
constexpr uint32_t kCustomCarbonMask = 16;
constexpr uint32_t kForcedTechniqueGroup = 4, kCarbonGroupId = 8;
uint32_t ReadGuestBE32(const uint8_t* base, uint32_t i) { return base[i]; }
bool bike;
int writes;
uint8_t shown;
std::map<std::string, std::string> labels;
void PauseMenuSetGameString(const char* key, const char* text) { labels[key] = text; }
void ShowMaskOnRows(uint8_t*, uint8_t mask) { shown = mask; }
void StoreInOwnedRecord(uint8_t*, uint32_t, uint32_t, uint32_t) { ++writes; }
bool IsMotorcycle(uint8_t*, uint32_t) { return bike; }
""" + source[source.index("constexpr uint32_t kShaderTechniqueMap"):source.index("}  // namespace", source.index("bool LacksCarbon"))] + source[source.index("constexpr uint8_t kGrpHood"):source.index("// slot ->")] + source[
    source.index("struct MenuRow"):source.index("constexpr uint32_t kFindState")
] + source[source.index("bool CarbonMenuCommand("):source.index("#else  // REXGLUE_HAS_XEO3_TARGET")] + """
int main() {
    uint8_t data[128]{};
    data[kCarbonGroupId] = 2;
    data[32 + kShaderTechniqueMap] = 80;
    data[32 + 20] = 92;
    data[92] = 96;
    assert(!LacksCarbon(data, 32, 0));
    data[kForcedTechniqueGroup] = 2;
    assert(LacksCarbon(data, 32, 0));
    data[84] = 1;
    assert(LacksCarbon(data, 32, 0));
    data[109] = 1;
    assert(!LacksCarbon(data, 32, 0));
    assert(LacksCarbon(data, 32, 1));
    g_trunk_pass = true;
    assert(LacksCarbon(data, 32, 1));
    auto& mask = data[1 + kCustomCarbonMask];
    assert(CarbonMenuCommand(data, kRefreshId, 1));
    assert(labels["RxCarbonRoofLabel"].find("SOFT TOP") != std::string::npos);
    bike = true;
    CarbonMenuCommand(data, kRefreshId, 1);
    assert(labels["RxCarbonExtrasLabel"].find("TANK") != std::string::npos);
    for (unsigned i = 0; i < 7; ++i) {
        assert(CarbonMenuCommand(data, kFirstId + i * 2 + 1, 1));
        assert(mask == 0 && shown == 0 && writes == 0);
    }
    CarbonMenuCommand(data, kFirstId + 15, 1);
    assert(mask == kGrpExtras && writes == 1);
    bike = false;
    CarbonMenuCommand(data, kRefreshId, 1);
    assert(labels["RxCarbonDoorsLabel"] == "DOORS");
    CarbonMenuCommand(data, kFirstId + 7, 1);
    assert(mask == (kGrpExtras | kGrpRoof) && writes == 2);
}
"""
if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        test = Path(folder) / "test.cpp"
        test.write_text(code, encoding="utf8", newline="\n")
        exe = Path(folder) / "test.exe"
        subprocess.run([sys.argv[1] if len(sys.argv) > 1 else "clang++", "-std=c++20", test, "-o", exe], check=True)
        subprocess.run([exe], check=True)

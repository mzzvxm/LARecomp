#include <cstdio>
#include <cstring>
#include <map>
#include <string>

#include "rpf3.h"
#include "test_drive.h"
#include <optional>

namespace {

int g_failed = 0;
std::string g_plant;

#define CHECK(cond)                                               \
  do {                                                            \
    if (!(cond)) {                                                \
      ++g_failed;                                                 \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                             \
  } while (0)

void Showroom(const char* path) {
    using namespace mc::modloader;
    Rpf3Reader archive;
    const auto shipped = [&](const std::string& file) {
        Rpf3Entry e;
        return g_plant != "stock-config" && archive.Find(file, e);
    };
    const auto lookup = [&](const std::string& file) -> std::optional<uint32_t> {
        Rpf3Entry e;
        if (archive.Find(file, e)) return e.flag;
        return std::nullopt;
    };
    CHECK(CheckShowroomModel("", 0, shipped, lookup) == nullptr);
    CHECK(CheckShowroomModel("absent_model", 0, shipped, lookup) != nullptr);
    CHECK(CheckShowroomModel("factory", 0, [](const std::string& file) {
        return g_plant != "stock-config" && file == "resources/vehicle/configs/factory.xcc";
    }, lookup) == nullptr);
    if (!path) {
        std::puts("stock showroom sweep skipped (supply --archive PATH)");
        return;
    }
    CHECK(archive.Open(path));
    std::vector<Rpf3Entry> entries;
    CHECK(archive.ListDirectory("resources/vehicle/configs", entries));
    size_t checked = 0;
    for (const auto& entry : entries) {
        if (entry.is_directory()) continue;
        std::vector<uint8_t> config;
        CHECK(archive.ReadPlainFile(entry, config));
        CHECK(config.size() >= 8176);
        if (config.size() < 8176) continue;
        const char* text = reinterpret_cast<const char*>(config.data() + 8109);
        const std::string model(text, std::find(text, text + 32, '\0'));
        CHECK(!model.empty() && model.size() < 32);
        CHECK(CheckShowroomModel(model, 300ull << 20, shipped, lookup) == nullptr);
        ++checked;
    }
    CHECK(checked > 0);
    std::printf("checked %zu stock configurations\n", checked);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "--plant") == 0) g_plant = argv[2];
    Showroom(argc == 3 && std::strcmp(argv[1], "--archive") == 0 ? argv[2] : nullptr);
    return g_failed ? 1 : 0;
}

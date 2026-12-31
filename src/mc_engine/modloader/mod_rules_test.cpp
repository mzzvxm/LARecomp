// Check of mod_rules.h and the other modloader pieces that need no game.
#include "gltf.h"
#include "mod_rules.h"
#include "objmesh.h"
#include "ordered_parallel.h"
#include "rim_shop.h"
#include "stream_files.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace rules = mc::modloader::rules;

int g_failures = 0;
int g_checks = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAILED: %s\n", what);
    }
}

// A car part with some spare submeshes, and the triangles written into it.
struct Part {
    size_t spare = 0;
    std::vector<int> written;
};

void SplitPasses() {
    // The first piece goes into the pass's own submesh, the others need a spare one.
    const auto place = [](Part& part, size_t i) {
        if (i != 0) {
            if (part.spare == 0) return false;
            --part.spare;
        }
        part.written.push_back(static_cast<int>(i));
        return true;
    };
    Part enough{2, {}};
    Check(rules::AllOrNothing(enough, 3, place) && enough.written.size() == 3 && enough.spare == 0,
          "split: every piece has a host");
    Part short_of_one{1, {}};
    Check(!rules::AllOrNothing(short_of_one, 3, place) && short_of_one.written.empty() &&
              short_of_one.spare == 1,
          "split: one host too few leaves the part untouched");
}

void CatalogNames() {
    Check(rules::CatalogName("whl_am_Juice-2"), "names: letters, digits, _ and -");
    Check(rules::CatalogName("abcdefghijklmnopqrstuvwxyz01234"), "names: 31 characters");
    Check(!rules::CatalogName("abcdefghijklmnopqrstuvwxyz012345"), "names: 32 characters");
    Check(!rules::CatalogName("my wheel - copy"), "names: blanks");
    Check(!rules::CatalogName("wheel{2}"), "names: braces");
    Check(!rules::CatalogName("roda_\xc3\xa9"), "names: outside ASCII");
    Check(!rules::CatalogName(""), "names: empty");
}

struct Rim {
    std::string mod_name, asset, file_name;
};

// One start: the rims as scanned (any order), sorted, then told apart.
std::vector<std::string> Start(std::vector<Rim> rims, std::vector<std::string>& remembered,
                               rules::RimOwners& owners) {
    rules::SortByName(rims, [](const Rim& rim) { return rim.asset; });
    rules::SeparateRepeated(
        rims, remembered, owners, [](const Rim& rim) { return rim.asset != "shipped"; },
        [](const Rim& rim) { return rim.asset + "_" + rim.mod_name; },
        [](const Rim&, const Rim&) { return false; },
        [](rules::Repeated, const Rim&, const std::string&, const std::string&) {});
    std::vector<std::string> got;
    for (const Rim& rim : rims) {
        got.push_back(rim.mod_name + "=" + rim.asset);
        if (std::find(remembered.begin(), remembered.end(), rim.asset) == remembered.end())
            remembered.push_back(rim.asset);
    }
    return got;
}

void UnlistedReport() {
    Check(rules::IsWheelList("Tune/Vehicle/wheel_models.list") &&
              rules::IsWheelList("tune/vehicle/wheel_models0012.list") &&
              !rules::IsWheelList("tune/vehicle/wheel_models.txt"),
          "unlisted: which files are wheel lists");
    Check(!rules::ReportUnlisted("Wheel.v2", {"other", "wheel.v2"}),
          "unlisted: nothing said for a wheel the mod's list names");
    Check(rules::ReportUnlisted("wheel.v2", {"wheel"}), "unlisted: said for one no list names");
}

void UnbuiltWheel() {
    const auto game = [](const std::string& name) { return name == "stock" || name == "donor"; };
    const auto content = [](const std::string& name) { return name == "bought"; };
    const auto model = [&](const char* asset, const char* donor, bool built) {
        return rules::StandInModel(asset, donor, "placeholder", built, game, content);
    };
    Check(model("mine", "donor", false) == "donor", "unbuilt: a new wheel looks like its donor");
    Check(model("mine", "", false) == "placeholder" && model("mine", "gone", false) == "placeholder",
          "unbuilt: the placeholder without a donor the game has");
    Check(model("mine", "donor", true).empty(), "unbuilt: a built wheel keeps its model");
    Check(model("stock", "donor", false).empty(), "unbuilt: a shipped wheel keeps the game's");
    Check(model("bought", "donor", false).empty(), "unbuilt: a content wheel keeps its own");
    Check(model("mine", "bought", false) == "placeholder",
          "unbuilt: a content donor cannot be copied");
}

void WheelPastCatalog() {
    const std::vector<std::string> names = {"whl_am_first", "whl_stk_nsn_350z", "my_wheel"};
    const auto shown = [&](uint32_t index, const char* car) {
        return rules::RimInCatalog(index, static_cast<uint32_t>(names.size()), car,
                                   [&](uint32_t i) { return std::string_view(names[i]); });
    };
    Check(shown(2, "vp_nsn_350z") == 2 && shown(0, "vp_nsn_350z") == 0,
          "past: a wheel in the catalog stays");
    Check(shown(3, "vp_nsn_350z") == 1 && shown(700, "VP_NSN_350Z") == 1 &&
              shown(0xFFFF, "vp_nsn_350z") == 1,
          "past: the car's own wheel");
    Check(shown(3, "vp_new_car") == 0 && shown(3, "") == 0,
          "past: the first wheel for a car without its own");
    Check(rules::RimInCatalog(7, 0, "vp_x", [](uint32_t) { return std::string_view(); }) == 7,
          "past: nothing to choose from");
    Check(rules::StockRimName("vpd_aud_rs4") == "whld_stk_aud_rs4" &&
              rules::StockRimName("vp_DUB_x") == "whl_am_tis_tis07",
          "past: the game's two other names");
}

void BrandPastCatalog() {
    Check(rules::BrandInCatalog(0, 16, 3) == 0 && rules::BrandInCatalog(15, 16, 3) == 15,
          "brand: one in the catalog stays");
    Check(rules::BrandInCatalog(16, 16, 3) == 3 && rules::BrandInCatalog(255, 16, 15) == 15,
          "brand: the car keeps the one it shows");
    Check(rules::BrandInCatalog(16, 16, 0xFFFFFFFFu) == 0 &&
              rules::BrandInCatalog(12, 4, 9) == 0,
          "brand: the first when it shows none");
    Check(rules::BrandInCatalog(5, 0, 1) == 5, "brand: nothing to choose from");
}

void RepeatedNames() {
    using Names = std::vector<std::string>;
    Check(rules::NameLess("ab", "a_mod"), "order: '_' after letters, as Windows lists them");
    Check(rules::NameLess("A2", "a10") == rules::NameLess("a2", "A10"), "order: case ignored");
    Check(rules::NameLess("a/z", "a b/a"), "order: folder by folder");
    Check(rules::NameLess("Mod", "mod") != rules::NameLess("mod", "Mod"), "order: never equal");
    {
        Names one, two;
        rules::RimOwners first, second;
        const Names got = Start({{"Beta", "x", ""}, {"alpha", "x", ""}}, one, first);
        Check(got == Start({{"alpha", "x", ""}, {"Beta", "x", ""}}, two, second) &&
                  got == Names{"alpha=x", "Beta=x_Beta"},
              "repeated: the same on every system, whatever order the folders list");
    }
    Names remembered;
    rules::RimOwners owners;
    Check(Start({{"zed", "x", ""}}, remembered, owners) == Names{"zed=x"} && owners["x"] == "zed",
          "owner: recorded");
    Check(Start({{"abe", "x", ""}, {"zed", "x", ""}}, remembered, owners) ==
              Names{"zed=x", "abe=x_abe"},
          "owner: keeps its name when an earlier mod brings the same one");
    Check(Start({{"abe", "x", ""}}, remembered, owners) == Names{"abe=x_abe"},
          "owner: the other keeps its own name alone");
    {
        Names names;
        rules::RimOwners kept;
        Start({{"b", "x", ""}}, names, kept);
        const rules::RimOwners file = kept;
        Check(Start({{"b2", "x", ""}}, names, kept) == Names{"b2=x"} && kept["x"] == "b2",
              "owner: a renamed folder takes the name over");
        Check(rules::KeptRimOwners(kept, file)["x"] == "b2", "owner: the new one is written");
        Check(Start({{"a", "x", ""}, {"b2", "x", ""}}, names, kept) == Names{"b2=x", "a=x_a"},
              "owner: a later mod that sorts first does not take it");
        Check(rules::KeptRimOwners({}, file)["x"] == "b", "owner: kept while no wheel has the name");
    }
    rules::RimOwners read = rules::ParseRimOwners(rules::FormatRimOrder({"x"}, owners));
    Check(read == owners, "rim_order.txt: owners read back");
    Check(rules::ParseRimOwners("# The rim catalog's order\r\n# end;\r\nx\r\n").empty(),
          "rim_order.txt: an older file has no owners");
    rules::RimOwners crlf = rules::ParseRimOwners("# owner X\tMy Mod\r\nx\r\n");
    Check(crlf["x"] == "My Mod", "rim_order.txt: edited on Windows");
}

void GtrTune() {
    const char* gtr = "vp_nsn_gtr_08";
    Check(rules::SkipsGtrPlaceholder("vp_nsn_gtr_08.xct", "VP_NSN_GTR_08", gtr, true),
          "tune: the GT-R's own mod leaves the placeholder out");
    Check(!rules::SkipsGtrPlaceholder("vp_nsn_gtr_08.xct", "vp_new_car", gtr, true),
          "tune: another car built on the GT-R gets its copy");
    Check(!rules::SkipsGtrPlaceholder("vp_nsn_gtr_08.xct", gtr, gtr, false),
          "tune: nothing left out without the restored car");
    Check(!rules::SkipsGtrPlaceholder("vp_nsn_gtr_08.xtp", gtr, gtr, true), "tune: only the tune");
}

void LogoSize() {
    Check(rules::LogoFits(4096, 4096) && rules::LogoFits(1, 1), "logo: up to 4096 a side");
    Check(!rules::LogoFits(1, 1000000) && !rules::LogoFits(4097, 1), "logo: longer is refused");
}

// A .glb of two primitives, each with three vertices and two triangles of 16-bit indices.
mc::modloader::Mesh LoadTwoPrimitives(const std::vector<uint16_t>& first, const std::vector<uint16_t>& last, bool& loaded) {
    std::string binary;
    const auto put = [&](const void* data, size_t size) { binary.append(static_cast<const char*>(data), size); };
    const float corners[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    put(corners, sizeof(corners));
    put(first.data(), 12);
    put(last.data(), 12);
    std::string json =
        R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":60}],"bufferViews":[)"
        R"({"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":12},)"
        R"({"buffer":0,"byteOffset":48,"byteLength":12}],"accessors":[)"
        R"({"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},)"
        R"({"bufferView":1,"componentType":5123,"count":6,"type":"SCALAR"},)"
        R"({"bufferView":2,"componentType":5123,"count":6,"type":"SCALAR"}],"meshes":[{"primitives":[)"
        R"({"attributes":{"POSITION":0},"indices":1},{"attributes":{"POSITION":0},"indices":2}]}],)"
        R"("nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0})";
    while (json.size() % 4) json += ' ';
    std::string file;
    const auto word = [&](uint32_t value) { file.append(reinterpret_cast<const char*>(&value), 4); };
    file += "glTF";
    word(2);
    word(static_cast<uint32_t>(12 + 8 + json.size() + 8 + binary.size()));
    word(static_cast<uint32_t>(json.size()));
    word(0x4E4F534A);
    file += json;
    word(static_cast<uint32_t>(binary.size()));
    word(0x004E4942);
    file += binary;

    const auto path = std::filesystem::temp_directory_path() / "larecomp_mod_rules_test.glb";
    std::ofstream(path, std::ios::binary).write(file.data(), static_cast<std::streamsize>(file.size()));
    mc::modloader::Mesh mesh;
    std::string error;
    loaded = mc::modloader::LoadGltf(path, mesh, error);
    std::filesystem::remove(path);
    return mesh;
}

void BadIndices() {
    using Indices = std::vector<uint32_t>;
    const std::vector<uint16_t> good = {0, 1, 2, 2, 1, 0};
    bool loaded = false;

    auto mesh = LoadTwoPrimitives(good, good, loaded);
    Check(loaded && mesh.bad_triangles == 0 && mesh.indices == Indices{0, 1, 2, 2, 1, 0, 3, 4, 5, 5, 4, 3},
          "glTF: a good file is as before");

    // 3 is the first number past a primitive's own three vertices, though the mesh as a whole has six.
    mesh = LoadTwoPrimitives({3, 1, 2, 2, 1, 0}, {0, 1, 2, 2, 1, 65535}, loaded);
    Check(loaded && mesh.bad_triangles == 2 && mesh.indices == Indices{2, 1, 0, 3, 4, 5},
          "glTF: a triangle past its primitive's vertices is left out");

    mesh = LoadTwoPrimitives({9, 9, 9, 9, 9, 9}, {9, 9, 9, 9, 9, 9}, loaded);
    Check(!loaded && mesh.bad_triangles == 4 && mesh.indices.empty(), "glTF: nothing but bad triangles is no model");
}

void BadVertices() {
    using mc::modloader::Mesh;
    using mc::modloader::MeshVertex;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    Mesh mesh;
    for (int i = 0; i < 6; ++i) {
        MeshVertex vertex;
        vertex.px = static_cast<float>(i);
        mesh.vertices.push_back(vertex);
    }
    mesh.vertices[1].py = nan;
    mesh.vertices[4].nx = inf;
    mesh.vertices[5].u = nan;
    mesh.indices = {0, 1, 2, 3, 4, 5};
    mesh.parts.resize(2);
    mesh.parts[0].vertex_count = 3;
    mesh.parts[1].first_vertex = 3;
    mesh.parts[1].vertex_count = 3;
    mc::modloader::DropNonFinite(mesh);
    Check(mesh.vertices.size() == 5 && std::all_of(mesh.vertices.begin(), mesh.vertices.end(),
                                                  [](const MeshVertex& v) {
                                                      return std::isfinite(v.px + v.py + v.pz +
                                                                           v.nx + v.ny + v.u);
                                                  }),
          "mesh: no vertex that is not a number is left");
    Check(mesh.indices == std::vector<uint32_t>{2, 3, 4}, "mesh: its triangle goes with it");
    Check(mesh.parts[0].vertex_count == 2 && mesh.parts[1].first_vertex == 2 &&
              mesh.parts[1].vertex_count == 3,
          "mesh: the parts still hold their own vertices");
}

// A .glb of one triangle with the colours given, `components` floats a vertex.
mc::modloader::Mesh LoadColoured(const std::vector<float>& colours, int components, bool& loaded,
                                 const std::string& field = {}, const std::string& replacement = {}) {
    const float corners[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    std::string binary(reinterpret_cast<const char*>(corners), sizeof(corners));
    binary.append(reinterpret_cast<const char*>(colours.data()), colours.size() * 4);
    const std::string type = components == 4 ? "VEC4" : "VEC3";
    std::string json =
        R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":)" + std::to_string(binary.size()) +
        R"(}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},)"
        R"({"buffer":0,"byteOffset":36,"byteLength":)" + std::to_string(colours.size() * 4) +
        R"(}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},)"
        R"({"bufferView":1,"componentType":5126,"count":3,"type":")" + type +
        R"("}],"meshes":[{"primitives":[{"attributes":{"POSITION":0,"COLOR_0":1}}]}],)"
        R"("nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0})";
    if (!field.empty()) json.replace(json.rfind(field), field.size(), replacement);
    while (json.size() % 4) json += ' ';
    std::string file = "glTF";
    const auto word = [&](uint32_t value) { file.append(reinterpret_cast<const char*>(&value), 4); };
    word(2);
    word(static_cast<uint32_t>(12 + 8 + json.size() + 8 + binary.size()));
    word(static_cast<uint32_t>(json.size()));
    word(0x4E4F534A);
    file += json;
    word(static_cast<uint32_t>(binary.size()));
    word(0x004E4942);
    file += binary;

    const auto path = std::filesystem::temp_directory_path() / "larecomp_mod_rules_test_colour.glb";
    std::ofstream(path, std::ios::binary).write(file.data(), static_cast<std::streamsize>(file.size()));
    mc::modloader::Mesh mesh;
    std::string error;
    loaded = mc::modloader::LoadGltf(path, mesh, error);
    std::filesystem::remove(path);
    return mesh;
}

void VertexColours() {
    bool loaded = false;
    auto mesh = LoadColoured({1, 0, 0, 1, 0, 1, 0, 0.5f, 2, -1, 1, 0}, 4, loaded);
    Check(loaded && mesh.vertices.size() == 3 && mesh.vertices[0].colour == 0xFFFF0000 &&
              mesh.vertices[1].colour == 0x8000FF00,
          "glTF: a vertex colour comes in the game's order");
    Check(loaded && mesh.vertices.size() == 3 && mesh.vertices[2].colour == 0x00FF00FF,
          "glTF: a colour out of range is clamped");
    Check(loaded && mesh.vertices.size() == 3 && mesh.vertices[0].lit == 0,
          "glTF: a colour nobody asked for is not written");

    const auto image = [&](const std::string& span) {
        auto result = LoadColoured(std::vector<float>(12, 1), 4, loaded, R"(}],"accessors")",
            R"(},{"buffer":0,)" + span + R"(}],"images":[{"bufferView":2}],"accessors")");
        return loaded && result.images.size() == 1 ? result.images[0].size() : size_t(-1);
    };
    Check(image(R"("byteOffset":80,"byteLength":4)") == 4, "embedded image at buffer end");
    Check(image(R"("byteOffset":80,"byteLength":5)") == 0, "embedded image past buffer");
    Check(image(R"("byteOffset":1e30,"byteLength":4)") == 0, "embedded image offset must fit");
    Check(image(R"("byteOffset":-5,"byteLength":4)") == 0, "negative embedded image offset");
    Check(image(R"("byteLength":-1)") == 0, "negative embedded image length");

    const auto missing = [&](const std::string& field, const std::string& replacement) {
        const auto result = LoadColoured(std::vector<float>(12, 1), 4, loaded, field, replacement);
        return loaded && result.vertices.size() == 3 && result.vertices[0].lit == -1;
    };
    Check(missing(R"("count":3)", R"("count":-1)"), "glTF: negative colour count");
    Check(missing(R"("count":3)", R"("count":1e30)"), "glTF: unrepresentable count");
    Check(missing(R"("byteOffset":36)", R"("byteOffset":-1)"), "glTF: negative view offset");
    Check(missing(R"("count":3)", R"("count":3,"byteOffset":-4)"), "glTF: negative accessor offset");
    Check(missing(R"("byteOffset":36)", R"("byteOffset":37)"), "glTF: past the buffer end");
    Check(missing(R"("byteLength":48)", R"("byteLength":48,"byteStride":-1)"), "glTF: negative stride");
    Check(missing(R"("byteLength":48)", R"("byteLength":48,"byteStride":2147483647)"), "glTF: stride past buffer");
    const auto safe = [&](const std::string& view, size_t floats = 12) {
        const auto result = LoadColoured(std::vector<float>(floats, 1), 4, loaded,
                                         ",\"byteLength\":" + std::to_string(floats * 4), view);
        return loaded && result.vertices.size() == 3 && result.vertices.back().colour == 0xFFFFFFFF;
    };
    Check(safe(R"(,"byteStride":256)", 132), "glTF: wide stride");
    Check(safe(R"(,"byteStride":18)", 13), "glTF: unaligned stride");
    Check(safe(R"(,"byteStride":4)"), "glTF: overlapping but readable colours");
    Check(safe(R"(,"byteStride":0)"), "glTF: zero stride uses packed elements");
    Check(safe(R"(,"byteLength":44)"), "glTF: short view inside buffer");
    Check(safe(R"(,"byteLength":0)"), "glTF: zero view length");
    Check(safe(""), "glTF: missing view length");
    mesh = LoadColoured({NAN, 0, 0, 1, 0, INFINITY, 0, 1, 1, 0, 0, 1}, 4, loaded);
    Check(loaded && mesh.vertices.size() == 3 && mesh.vertices[0].lit == -1 &&
              mesh.vertices[1].lit == -1 && mesh.vertices[2].lit == 0, "glTF: skip non-finite colours");

    mesh = LoadColoured({1, 0, 0, 0, 1, 0, 0, 0, 1}, 3, loaded);
    Check(loaded && mesh.vertices.size() == 3 && mesh.vertices[0].lit == -1,
          "glTF: a colour without alpha is left out");
}

void SimplifiedMesh() {
    // A flat 21 x 21 grid, all of it in one zone and one colour.
    mc::modloader::Mesh mesh;
    for (uint32_t y = 0; y < 21; ++y) {
        for (uint32_t x = 0; x < 21; ++x) {
            mc::modloader::MeshVertex vertex;
            vertex.px = static_cast<float>(x);
            vertex.pz = static_cast<float>(y);
            vertex.zone = 7;
            vertex.lit = 1;
            vertex.colour = 0x40302010;
            mesh.vertices.push_back(vertex);
            if (x == 20 || y == 20) continue;
            const uint32_t at = y * 21 + x;
            mesh.indices.insert(mesh.indices.end(), {at, at + 1, at + 21, at + 1, at + 22, at + 21});
        }
    }
    const bool fits = mc::modloader::SimplifyMeshToFit(mesh, 100, 600);
    Check(fits && mesh.vertices.size() <= 100 && !mesh.indices.empty(), "simplify: the grid fits");
    Check(std::all_of(mesh.vertices.begin(), mesh.vertices.end(),
                      [](const mc::modloader::MeshVertex& v) {
                          return v.zone == 7 && v.lit == 1 && v.colour == 0x40302010;
                      }),
          "simplify: zone and colour are kept");
}

void RecessedRim() {
    using namespace mc::modloader;
    Mesh wheel;
    // Front lip at -0.4, open back at +0.4, hub behind the midpoint.
    wheel.vertices = {{-0.4f, 1, 0}, {0.4f, -1, 0}, {0.06f, 0, 0},
                      {0.1f, 0.3f, -0.2f}, {0.1f, 0.3f, 0.2f}, {0.1f, 0.7f, 0}};
    wheel.indices = {3, 4, 5};
    wheel.vertices[3].nx = -0.6f;
    wheel.vertices[3].ny = 0.8f;
    for (bool reversed : {false, true}) {
        Mesh rim = wheel;
        if (reversed) TransformMesh(rim, 180, 0, 0, 1);
        SplitRimZones(rim, 0.30f, 0.84f);
        AlignMeshToAxle(rim, -0.25f);
        Check(std::abs(rim.vertices[0].px + 0.25f) < 1e-5f && rim.vertices[3].pz < 0,
              "recessed spokes face outward from either starting orientation");
        const auto& spoke = rim.vertices[3];
        Check(spoke.px < -0.1f && spoke.px > -0.25f &&
              std::abs(rim.vertices[1].px - 0.55f) < 1e-5f,
              "the face clears the brake without moving the back of the barrel");
        Check(spoke.nx < -0.6f && std::abs(std::hypot(spoke.nx, spoke.ny) - 1) < 1e-5f,
              "the spoke normal follows the change in depth");
    }
    wheel.indices.insert(wheel.indices.end(), {3, 5, 4});
    AlignMeshToAxle(wheel, -0.25f);
    Check(std::abs(wheel.vertices[1].px + 0.25f) < 1e-5f, "two-sided spokes still use the hub");
}

void PurchaseBits() {
    Check(rules::HasPurchaseBit(149, 150), "bought: the last wheel with a bit");
    Check(!rules::HasPurchaseBit(150, 150) && !rules::HasPurchaseBit(400, 150),
          "bought: past the bits nothing is remembered");
}

// Two mods' shops with the same brand id, one with a logo of its own.
void RimShop() {
    namespace shop = larecomp::rim_shop;
    const std::filesystem::path file =
        std::filesystem::temp_directory_path() / "larecomp_mod_rules_test_rim_shop.txt";
    std::vector<shop::Brand> brands;
    std::vector<std::string> errors;
    std::ofstream(file) << "brand juiced 2\nlogo art.png\nrim a 100 First one\nrim b 200\n";
    shop::Parse(file, "one", brands, errors);
    std::ofstream(file) << "brand juiced 3\nlogo old.bitmap art.png\nrim c 300\nrim gone 1\n"
                           "logo ../art.png\n";
    shop::Parse(file, "two", brands, errors);
    std::error_code ec;
    std::filesystem::remove(file, ec);
    Check(brands.size() == 2 && brands[0].logo.filename() == "art.png" &&
              brands[1].logo.filename() == "art.png" && brands[0].wheels.size() == 2 &&
              brands[0].wheels[0].label == "First one",
          "shop: brands, logos and names read");
    Check(errors.size() == 1, "shop: a logo outside the mod's folder is refused");

    std::string menu =
        "<scxml>\n  <state id=\"rim_stock\">\n    <data name=\"fs_mfr\" expr=\"5\"></data>\n"
        "  </state>\n</scxml>\n";
    std::string tabs =
        "<state id=\"RimSelectMenu\">\n    <onenter expr=\"nav.setFlashArray('tabs',0,5)\">"
        "</onenter>\n</state>\n";
    errors.clear();
    const size_t listed = shop::Merge(brands, {"z", "a", "b", "c"}, menu, tabs, errors);
    Check(listed == 3 && errors.size() == 1, "shop: a wheel in no list is named and left out");
    Check(menu.find("id=\"rim_juiced\"") != std::string::npos &&
              menu.find("id=\"rim_juiced_2\"") != std::string::npos,
          "shop: two brands of one id get a state each");
    Check(menu.find("name=\"index\" expr=\"3\"") != std::string::npos,
          "shop: a wheel names its place in the catalog");
    Check(tabs.find("'tabs',1,2)") != std::string::npos &&
              tabs.find("'tabs',2,3)") != std::string::npos,
          "shop: a tab per brand, with its logo");
    Check(shop::Rows() == 2 && shop::Tabs() == 3, "shop: rows and tabs counted");
}

}  // namespace

// Work done on several threads is used on the caller's, in order, whatever
// order it is finished in, and nothing runs far ahead of its turn.
void OrderedBuilds() {
    using mc::modloader::BuildThreads;
    using mc::modloader::OrderedParallel;
    Check(BuildThreads(0) == 1 && BuildThreads(1) == 1 && BuildThreads(2) == 1 && BuildThreads(8) == 7 &&
              BuildThreads(64) == 8,
          "one core is left, and the threads are bounded");
    const auto run = [](unsigned threads, size_t count, bool slow_use = false) {
        const auto caller = std::this_thread::get_id();
        std::atomic<size_t> used{0};
        std::atomic<bool> ran_ahead{false}, elsewhere{false};
        std::vector<std::string> out;
        OrderedParallel(
            count, threads,
            [&](size_t i) {
                if (i >= used.load() + size_t{threads} * 2 + 1) ran_ahead = true;
                // Uneven, so that items finish out of order.
                for (size_t n = (i * 7919) % 50; n; --n) std::this_thread::yield();
                return std::to_string(i * i);
            },
            [&](size_t i, std::string result) {
                if (std::this_thread::get_id() != caller) elsewhere = true;
                // Slower than the threads, which would run off if nothing held them.
                if (slow_use) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                out.push_back(std::to_string(i) + "=" + result);
                used = i + 1;
            });
        Check(!ran_ahead, "no item starts far ahead of the one in use");
        Check(!elsewhere, "results are used on the calling thread");
        return out;
    };
    const std::vector<std::string> one = run(1, 200);
    Check(one.size() == 200 && one[13] == "13=169", "one thread uses every result");
    for (unsigned threads : {2u, 3u, 8u, 32u})
        for (int repeat = 0; repeat < 5; ++repeat)
            Check(run(threads, 200) == one, "many threads give what one gives, in the same order");
    Check(run(4, 60, true).size() == 60, "a slow use holds the threads back");
    Check(run(8, 0).empty() && run(8, 1).size() == 1, "nothing and one item");

    for (unsigned threads : {1u, 8u}) {
        size_t used = 0;
        bool thrown = false;
        try {
            OrderedParallel(
                50, threads,
                [](size_t i) {
                    if (i == 20) throw std::runtime_error("item 20");
                    return i;
                },
                [&](size_t, size_t) { ++used; });
        } catch (const std::runtime_error&) {
            thrown = true;
        }
        Check(thrown && used == 20, "an item's exception comes out in its turn");
        thrown = false;
        try {
            OrderedParallel(
                50, threads, [](size_t i) { return i; },
                [](size_t i, size_t) {
                    if (i == 3) throw std::runtime_error("use 3");
                });
        } catch (const std::runtime_error&) {
            thrown = true;
        }
        Check(thrown, "a failure in use ends the work and its threads");
    }
}

void OpenFileTable() {
    using namespace mc::modloader;
    Check(StreamCapacity(17000, false) == 17000, "without mods the table is the game's");
    Check(StreamCapacity(1024, true) == 1024, "other tables stay as asked");
    Check(StreamCapacity(17000, true) == 32767, "with mods the last handle number stays unused");
    ModStreamCosts costs;
    costs["b_car"] = {{"car:vp_b", 220}};
    costs["A_car"] = {{"car:vp_a", 220}};
    costs["c_car"] = {{"car:vp_c", 220}};
    costs["d_copy"] = {{"car:vp_a", 220}};
    costs["e_small"] = {{"tune/x", 1}};
    costs["f_paint"] = {};
    Check(ModsBeyondStreamBudget(costs, 661).empty(), "everything fits, a car two mods ship counted once");
    Check(ModsBeyondStreamBudget(costs, 660) == std::set<std::string>{"e_small"}, "the last one goes first");
    Check(ModsBeyondStreamBudget(costs, 440) == std::set<std::string>({"c_car", "e_small"}),
          "whole mods from the end; a mod that adds nothing new stays");
    Check(ModsBeyondStreamBudget(costs, 0) == std::set<std::string>({"A_car", "b_car", "c_car", "d_copy", "e_small"}),
          "no room for any");
    costs["0_huge"] = {{"car:vp_huge", 1000}};
    Check(ModsBeyondStreamBudget(costs, 661) == std::set<std::string>{"0_huge"},
          "a mod that is too big on its own leaves alone, not with every mod after it");
}

int main() {
    OpenFileTable();
    using larecomp::rim_shop::FitsMovie;
    Check(FitsMovie(1u | (2u << 15)) && !FitsMovie(0), "movie needs a virtual segment");
    Check(!FitsMovie(0x7FFFu) && !FitsMovie(1u | (0x7FFFu << 15)),
          "movie segments cannot wrap into a small allocation");
    Check(!FitsMovie((8u << 11) | 1024u | (1u << 15)), "movie size includes both segments");
    PurchaseBits();
    RimShop();
    LogoSize();
    BadVertices();
    BadIndices();
    VertexColours();
    SimplifiedMesh();
    RecessedRim();
    GtrTune();
    RepeatedNames();
    CatalogNames();
    UnlistedReport();
    UnbuiltWheel();
    WheelPastCatalog();
    BrandPastCatalog();
    SplitPasses();
    OrderedBuilds();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}

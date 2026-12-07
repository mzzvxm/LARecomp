#pragma once
//
// The light effects of a rig file (mod_rig.cpp): [[value]], [[mesh]] and [[sprite]]. The format is described for mod
// authors on the Car Rigs page of the project's wiki; gpu/vehicle_fx.h says what is drawn.

#include "gpu/vehicle_fx.h"
#include "mc_engine/modloader/objmesh.h"
#include "mc_engine/modloader/texture.h"
#include "mod_rig_rules.h"

#include <toml++/toml.hpp>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace mc::modrig {

namespace fx = larecomp::gpu::vehicle_fx;

// A number a file names, for its expressions to share.
struct Value {
    Expression target;
    Smoothing smoothing;
    Curve curve;
};

// Where a part goes this update; every field may follow an expression.
struct PoseRule {
    Vec3 pivot{};
    Expression scale[3];
    Expression offset[3];
    Vec3 axis{0, 1, 0};
    Expression angle;  // degrees
    bool turns = false;
};

struct MeshRule {
    uint32_t shape = 0, picture = 0;
    Vec3 colour{1, 1, 1};
    Expression intensity;
    PoseRule pose;
    Expression uv_offset[2];
    bool both_sides = false;
};

struct SpriteRule {
    uint32_t picture = 0;
    Vec3 colour{1, 1, 1};
    Expression intensity;
    PoseRule pose;
    Vec3 position{};
    float size[2] = {};
    Expression size_scale;
    uint32_t count = 1;
    Vec3 step{};
    float size_end[2] = {};
    float intensity_end = 1;
};

struct Visuals {
    std::vector<Value> values;
    std::vector<MeshRule> meshes;
    std::vector<SpriteRule> sprites;
    std::shared_ptr<const fx::Asset> asset;  // null: nothing to draw
};

// One update of the parts, from the car's inputs and the file's values.
inline fx::Parts Evaluate(const Visuals& visuals, const Inputs& in, const float* values) {
    const auto pose = [&](const PoseRule& rule) {
        fx::Pose out;
        out.pivot = rule.pivot;
        for (int k = 0; k < 3; ++k) {
            out.scale[k] = std::clamp(rule.scale[k].Evaluate(in, values), -100.0f, 100.0f);
            out.offset[k] = std::clamp(rule.offset[k].Evaluate(in, values), -100.0f, 100.0f);
        }
        if (rule.turns) out.turn = Rotation(rule.axis, rule.angle.Evaluate(in, values) * 0.017453292519943295f);
        return out;
    };
    const auto lit = [](const Vec3& colour, float intensity) {
        intensity = std::clamp(intensity, 0.0f, 1000.0f);
        return Vec3{colour[0] * intensity, colour[1] * intensity, colour[2] * intensity};
    };
    fx::Parts parts;
    for (const MeshRule& m : visuals.meshes) {
        fx::MeshDraw d;
        d.shape = m.shape;
        d.picture = m.picture;
        d.colour = lit(m.colour, m.intensity.Evaluate(in, values));
        if (!fx::detail::Shows(d.colour)) continue;
        d.pose = pose(m.pose);
        for (int k = 0; k < 2; ++k) {
            const float o = m.uv_offset[k].Evaluate(in, values);
            d.uv_offset[k] = o - std::floor(o);
        }
        d.both_sides = m.both_sides;
        parts.meshes.push_back(d);
    }
    for (const SpriteRule& s : visuals.sprites) {
        const float intensity = s.intensity.Evaluate(in, values);
        const float scale = s.size_scale.Evaluate(in, values);
        if (!(intensity > 0) || !(scale > 0)) continue;
        const fx::Pose placed = pose(s.pose);
        for (uint32_t i = 0; i < s.count; ++i) {
            const float t = float(i) / float(s.count);
            fx::SpriteDraw d;
            d.picture = s.picture;
            Vec3 p;
            for (int k = 0; k < 3; ++k) p[k] = s.position[k] + s.step[k] * float(i);
            d.centre = fx::Place(placed, p);
            d.half_width = 0.5f * (s.size[0] + (s.size_end[0] - s.size[0]) * t) * std::min(scale, 100.0f);
            d.half_height = 0.5f * (s.size[1] + (s.size_end[1] - s.size[1]) * t) * std::min(scale, 100.0f);
            d.colour = lit(s.colour, intensity * (1.0f + (s.intensity_end - 1.0f) * t));
            if (fx::detail::Shows(d.colour)) parts.sprites.push_back(d);
        }
    }
    return parts;
}

// ── reading ──────────────────────────────────────────────────────────

namespace visualfile {

constexpr size_t kMaxValues = 64, kMaxParts = 64, kMaxPictures = 16, kMaxVertices = 8192, kMaxIndices = 24576;
constexpr uint32_t kMaxSide = 2048, kMaxCount = 64;
constexpr size_t kMaxFileBytes = size_t(24) << 20;

inline bool Known(const toml::table& table, std::initializer_list<std::string_view> keys, std::string& error) {
    for (const auto& [key, node] : table) {
        bool known = false;
        for (std::string_view k : keys) known |= k == key.str();
        if (!known) return error = "unknown key \"" + std::string(key.str()) + "\"", false;
    }
    return true;
}

inline bool Numbers(const toml::node_view<const toml::node>& node, float* out, size_t n) {
    const toml::array* list = node.as_array();
    if (!list || list->size() != n) return false;
    for (size_t i = 0; i < n; ++i) {
        const auto v = (*list)[i].value<double>();
        if (!v || !std::isfinite(*v) || std::fabs(*v) > 1e4) return false;
        out[i] = float(*v);
    }
    return true;
}

// A number or an expression written as text. Absent: `otherwise`.
inline bool Field(const toml::node_view<const toml::node>& node, const char* otherwise,
                  const std::vector<std::string>& names, Expression& out, std::string& error) {
    std::string text = otherwise;
    if (node) {
        if (const auto written = node.value_exact<std::string>()) text = *written;
        else if (const auto number = node.value<double>(); number && std::isfinite(*number)) text = std::to_string(*number);
        else return error = "a number or an expression expected", false;
    }
    return out.Parse(text, error, &names);
}

inline bool Fields(const toml::table& table, const char* key, const char* otherwise,
                   const std::vector<std::string>& names, Expression* out, size_t n, std::string& error) {
    const toml::array* list = table[key].as_array();
    if (table.contains(key) && (!list || list->size() != n))
        return error = std::string(key) + " is " + std::to_string(n) + " numbers or expressions", false;
    for (size_t i = 0; i < n; ++i) {
        const toml::node_view<const toml::node> node(list ? list->get(i) : nullptr);
        if (!Field(node, otherwise, names, out[i], error)) return error = std::string(key) + ": " + error, false;
    }
    return true;
}

// A file of the mod's own: a relative path that stays inside its folder, of a sane size.
inline bool Inside(const std::filesystem::path& folder, const std::string& name, std::filesystem::path& out) {
    if (name.empty()) return false;
    const std::filesystem::path relative(name);
    if (relative.has_root_name() || relative.has_root_directory()) return false;
    for (const auto& part : relative)
        if (part == "..") return false;
    out = folder / relative;
    std::error_code ec;
    const auto size = std::filesystem::file_size(out, ec);
    return !ec && size <= kMaxFileBytes;
}

struct Loader {
    std::filesystem::path folder;
    fx::Asset& asset;
    std::map<std::string, uint32_t> pictures, shapes;

    bool Picture(const std::string& name, uint32_t& index, std::string& error) {
        if (const auto found = pictures.find(name); found != pictures.end()) return index = found->second, true;
        std::filesystem::path path;
        if (!Inside(folder, name, path)) return error = "texture \"" + name + "\": not a file of the mod's", false;
        std::ifstream in(path, std::ios::binary);
        const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
        fx::Picture picture;
        mc::modloader::Image decoded = mc::modloader::DecodePicture(bytes);
        picture.width = decoded.width;
        picture.height = decoded.height;
        picture.rgba = std::move(decoded.rgba);
        if (!picture.Whole() || picture.width > kMaxSide || picture.height > kMaxSide)
            return error = "texture \"" + name + "\": not a PNG or DDS of at most 2048 x 2048", false;
        if (asset.pictures.size() >= kMaxPictures) return error = "too many textures", false;
        index = uint32_t(asset.pictures.size());
        asset.pictures.push_back(std::move(picture));
        return pictures[name] = index, true;
    }

    bool Shape(const std::string& name, uint32_t& index, std::string& error) {
        if (const auto found = shapes.find(name); found != shapes.end()) return index = found->second, true;
        std::filesystem::path path;
        if (!Inside(folder, name, path)) return error = "mesh \"" + name + "\": not a file of the mod's", false;
        mc::modloader::Mesh mesh;
        if (!mc::modloader::LoadObj(path, mesh, error)) return error = "mesh \"" + name + "\": " + error, false;
        if (mesh.indices.empty() || mesh.vertices.size() > kMaxVertices || mesh.indices.size() > kMaxIndices)
            return error = "mesh \"" + name + "\": empty, or over 8192 vertices or 8192 triangles", false;
        fx::Shape shape;
        for (const auto& v : mesh.vertices) {
            shape.positions.push_back({v.px, v.py, v.pz});
            shape.uvs.push_back({v.u, v.v});
        }
        shape.indices = mesh.indices;
        index = uint32_t(asset.shapes.size());
        asset.shapes.push_back(std::move(shape));
        return shapes[name] = index, true;
    }
};

inline bool Axis(const toml::node_view<const toml::node>& node, Vec3& out) {
    if (const auto name = node.value_exact<std::string>()) {
        for (int k = 0; k < 3; ++k)
            if (*name == std::string(1, "xyz"[k])) {
                out = {};
                out[k] = 1;
                return true;
            }
        return false;
    }
    if (!Numbers(node, out.data(), 3)) return false;
    const float length = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
    if (!(length > 1e-6f)) return false;
    for (float& v : out) v /= length;
    return true;
}

// pivot, scale, offset, turn_axis, turn_angle: shared by meshes and sprites.
inline bool ReadPose(const toml::table& table, const std::vector<std::string>& names, PoseRule& out, std::string& error) {
    if (table.contains("pivot") && !Numbers(table["pivot"], out.pivot.data(), 3)) return error = "pivot is [x, y, z]", false;
    if (!Fields(table, "scale", "1", names, out.scale, 3, error) || !Fields(table, "offset", "0", names, out.offset, 3, error))
        return false;
    out.turns = table.contains("turn_angle");
    if (table.contains("turn_axis") && !Axis(table["turn_axis"], out.axis)) return error = "turn_axis is x, y, z or [x, y, z]", false;
    return Field(table["turn_angle"], "0", names, out.angle, error);
}

inline bool ReadColour(const toml::table& table, Vec3& out, std::string& error) {
    if (table.contains("colour") && !Numbers(table["colour"], out.data(), 3)) return error = "colour is [r, g, b]", false;
    return true;
}

inline bool ReadValue(const toml::table& table, std::vector<std::string>& names, Value& out, std::string& error) {
    if (!Known(table, {"name", "value", "rate", "smooth", "curve"}, error)) return false;
    const std::string name = table["name"].value_or(std::string());
    bool word = !name.empty() && !std::isdigit(static_cast<unsigned char>(name[0]));
    for (char c : name) word &= std::isalnum(static_cast<unsigned char>(c)) || c == '_';
    Expression taken;
    std::string unused;
    if (!word || taken.Parse(name, unused, &names)) return error = "a value needs a new name of letters, digits and _", false;
    if (!Field(table["value"], "", names, out.target, error)) return error = name + ": " + error, false;
    if (table.contains("rate")) {
        float rate[2];
        if (!Numbers(table["rate"], rate, 2) || rate[0] < 0 || rate[1] < 0) return error = name + ": rate is [towards, back]", false;
        out.smoothing.rise = rate[0];
        out.smoothing.fall = rate[1];
    }
    if (table.contains("smooth")) {
        const auto smooth = table["smooth"].value<double>();
        if (!smooth || !(*smooth > 0)) return error = name + ": smooth is a positive number", false;
        out.smoothing.response = float(*smooth);
    }
    if (table.contains("curve")) {
        const toml::array* points = table["curve"].as_array();
        if (!points || points->size() < 2 || points->size() > 16) return error = name + ": curve is 2 to 16 [in, out] points", false;
        for (const auto& node : *points) {
            float p[2];
            if (!Numbers(toml::node_view<const toml::node>(&node), p, 2) ||
                (!out.curve.points.empty() && !(p[0] > out.curve.points.back().first)))
                return error = name + ": curve is [in, out] points, in rising", false;
            out.curve.points.emplace_back(p[0], p[1]);
        }
    }
    names.push_back(name);
    return true;
}

}  // namespace visualfile

// Reads [[value]] into `out` and the names expressions may then use into `names`.
inline bool ReadValues(const toml::table& file, std::vector<std::string>& names, Visuals& out, std::string& error) {
    if (!file.contains("value")) return true;
    const toml::array* list = file["value"].as_array();
    if (!list || list->empty() || list->size() > visualfile::kMaxValues) return error = "[[value]]: 1 to 64", false;
    for (const auto& node : *list) {
        const toml::table* entry = node.as_table();
        Value value;
        if (!entry) return error = "[[value]] expected", false;
        if (!visualfile::ReadValue(*entry, names, value, error)) return false;
        out.values.push_back(std::move(value));
    }
    return true;
}

// Reads [[mesh]] and [[sprite]], with the files they name from the mod's folder (models/<mod>).
inline bool ReadParts(const toml::table& file, const std::filesystem::path& folder, const std::string& name,
                      const std::vector<std::string>& names, Visuals& out, std::string& error) {
    using namespace visualfile;
    if (!file.contains("mesh") && !file.contains("sprite")) return true;
    auto asset = std::make_shared<fx::Asset>();
    asset->name = name;
    Loader loader{folder, *asset, {}, {}};
    const auto list = [&](const char* key, const toml::array*& entries) {
        entries = file[key].as_array();
        if (file.contains(key) && (!entries || entries->empty() || entries->size() > kMaxParts))
            return error = std::string("[[") + key + "]]: 1 to 64", false;
        return true;
    };
    const toml::array* meshes = nullptr;
    const toml::array* sprites = nullptr;
    if (!list("mesh", meshes) || !list("sprite", sprites)) return false;
    if (meshes) {
        for (const auto& node : *meshes) {
            const toml::table* t = node.as_table();
            MeshRule m;
            if (!t) return error = "[[mesh]] expected", false;
            if (!Known(*t, {"file", "texture", "colour", "intensity", "pivot", "scale", "offset", "turn_axis", "turn_angle",
                            "uv_offset", "both_sides"},
                       error) ||
                !loader.Shape((*t)["file"].value_or(std::string()), m.shape, error) ||
                !loader.Picture((*t)["texture"].value_or(std::string()), m.picture, error) || !ReadColour(*t, m.colour, error) ||
                !Field((*t)["intensity"], "1", names, m.intensity, error) || !ReadPose(*t, names, m.pose, error) ||
                !Fields(*t, "uv_offset", "0", names, m.uv_offset, 2, error))
                return error = "[[mesh]] " + error, false;
            m.both_sides = (*t)["both_sides"].value_or(false);
            out.meshes.push_back(std::move(m));
        }
    }
    if (sprites) {
        for (const auto& node : *sprites) {
            const toml::table* t = node.as_table();
            SpriteRule s;
            if (!t) return error = "[[sprite]] expected", false;
            if (!Known(*t, {"texture", "colour", "intensity", "pivot", "scale", "offset", "turn_axis", "turn_angle", "position",
                            "size", "size_scale", "count", "step", "size_end", "intensity_end"},
                       error) ||
                !loader.Picture((*t)["texture"].value_or(std::string()), s.picture, error) || !ReadColour(*t, s.colour, error) ||
                !Field((*t)["intensity"], "1", names, s.intensity, error) || !ReadPose(*t, names, s.pose, error) ||
                !Field((*t)["size_scale"], "1", names, s.size_scale, error))
                return error = "[[sprite]] " + error, false;
            if (!Numbers((*t)["position"], s.position.data(), 3) || !Numbers((*t)["size"], s.size, 2))
                return error = "[[sprite]] needs position = [x, y, z] and size = [width, height]", false;
            s.size_end[0] = s.size[0];
            s.size_end[1] = s.size[1];
            if (t->contains("count")) {
                const auto count = (*t)["count"].value<int64_t>();
                if (!count || *count < 1 || *count > kMaxCount) return error = "[[sprite]] count is 1 to 64", false;
                s.count = uint32_t(*count);
            }
            if (t->contains("step") && !Numbers((*t)["step"], s.step.data(), 3)) return error = "[[sprite]] step is [x, y, z]", false;
            if (t->contains("size_end") && !Numbers((*t)["size_end"], s.size_end, 2))
                return error = "[[sprite]] size_end is [width, height]", false;
            if (t->contains("intensity_end")) {
                const auto end = (*t)["intensity_end"].value<double>();
                if (!end || !(*end >= 0)) return error = "[[sprite]] intensity_end is a number, 0 or more", false;
                s.intensity_end = float(*end);
            }
            out.sprites.push_back(std::move(s));
        }
    }
    out.asset = std::move(asset);
    return true;
}

}  // namespace mc::modrig

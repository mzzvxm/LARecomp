#include "objmesh.h"
#include "read_failures.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <map>
#include <sstream>

namespace mc::modloader {

namespace {

struct Key {
    int position = 0;
    int uv = 0;
    int normal = 0;

    bool operator<(const Key& other) const {
        if (position != other.position) return position < other.position;
        if (uv != other.uv) return uv < other.uv;
        return normal < other.normal;
    }
};

// Resolves an .obj index, which is 1-based and may be negative (relative to the
// end of the list). Returns -1 when absent.
int ResolveIndex(const std::string& token, size_t count) {
    if (token.empty()) return -1;
    const long value = std::strtol(token.c_str(), nullptr, 10);
    if (value > 0) return static_cast<int>(value - 1);
    if (value < 0) return static_cast<int>(static_cast<long>(count) + value);
    return -1;
}

Key ParseFaceVertex(const std::string& token, size_t positions, size_t uvs, size_t normals) {
    std::string parts[3];
    int slot = 0;
    for (char c : token) {
        if (c == '/') {
            if (++slot > 2) break;
            continue;
        }
        parts[slot].push_back(c);
    }
    return Key{ResolveIndex(parts[0], positions), ResolveIndex(parts[1], uvs),
               ResolveIndex(parts[2], normals)};
}

}  // namespace

void Mesh::Bounds(float min_out[3], float max_out[3]) const {
    for (int i = 0; i < 3; ++i) {
        min_out[i] = std::numeric_limits<float>::max();
        max_out[i] = -std::numeric_limits<float>::max();
    }
    for (const auto& vertex : vertices) {
        const float p[3] = {vertex.px, vertex.py, vertex.pz};
        for (int i = 0; i < 3; ++i) {
            min_out[i] = std::min(min_out[i], p[i]);
            max_out[i] = std::max(max_out[i], p[i]);
        }
    }
    if (vertices.empty()) {
        for (int i = 0; i < 3; ++i) min_out[i] = max_out[i] = 0.0f;
    }
}

// The rest of an .obj line after its tag, trimmed. A name may hold spaces, so
// it cannot be read with the stream extractor the numeric tags use.
std::string RestOfLine(std::istringstream& stream) {
    std::string text;
    std::getline(stream, text);
    const char* const blank = " \t\r";
    const size_t first = text.find_first_not_of(blank);
    const size_t last = text.find_last_not_of(blank);
    return first == std::string::npos ? std::string() : text.substr(first, last - first + 1);
}

void DropNonFinite(Mesh& mesh) {
    const auto finite = [](float a, float b, float c) {
        return std::isfinite(a) && std::isfinite(b) && std::isfinite(c);
    };
    constexpr uint32_t kGone = 0xFFFFFFFFu;
    std::vector<uint32_t> remap(mesh.vertices.size(), kGone);
    uint32_t next = 0;
    const bool skinned = mesh.skin.size() == mesh.vertices.size();
    for (size_t i = 0; i < mesh.vertices.size(); ++i) {
        MeshVertex vertex = mesh.vertices[i];
        if (!finite(vertex.px, vertex.py, vertex.pz)) continue;
        if (!finite(vertex.nx, vertex.ny, vertex.nz)) {
            vertex.nx = vertex.nz = 0.0f;
            vertex.ny = 1.0f;
        }
        if (!finite(vertex.u, vertex.v, 0.0f)) vertex.u = vertex.v = 0.0f;
        mesh.vertices[next] = vertex;
        if (skinned) mesh.skin[next] = mesh.skin[i];
        remap[i] = next++;
    }
    if (next == mesh.vertices.size()) return;

    for (MeshPart& part : mesh.parts) {
        uint32_t first = kGone, count = 0;
        for (size_t i = part.first_vertex;
             i < size_t{part.first_vertex} + part.vertex_count && i < remap.size(); ++i) {
            if (remap[i] == kGone) continue;
            if (first == kGone) first = remap[i];
            ++count;
        }
        part.first_vertex = first == kGone ? 0 : first;
        part.vertex_count = count;
    }
    mesh.vertices.resize(next);
    if (skinned) mesh.skin.resize(next);

    size_t kept = 0;
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        uint32_t corner[3];
        bool whole = true;
        for (int c = 0; c < 3; ++c) {
            const uint32_t index = mesh.indices[i + c];
            corner[c] = index < remap.size() ? remap[index] : kGone;
            whole = whole && corner[c] != kGone;
        }
        if (!whole) continue;
        for (int c = 0; c < 3; ++c) mesh.indices[kept++] = corner[c];
    }
    mesh.indices.resize(kept);
}

bool LoadObj(const std::filesystem::path& path, Mesh& out, std::string& error) {
    std::ifstream in(path);
    if (!in) {
        NoteReadFailure(path.string());
        error = "cannot open " + path.string();
        return false;
    }

    std::vector<float> positions;  // xyz triples
    std::vector<float> uvs;        // uv pairs
    std::vector<float> normals;    // xyz triples
    std::map<Key, uint32_t> unique;

    out.vertices.clear();
    out.indices.clear();
    out.parts.clear();

    // The named runs of a .obj, which used to be thrown away.
    //
    // A character is one thing and does not need them. A car is not: it arrives
    // as one file holding the shell, both bumpers, the doors and the cabin, and
    // `o <name>` is what says where each begins. That name is what a parts.txt
    // slot line matches against, and the material name beside it is what the
    // shader map keys off -- the same two fields a glTF primitive already fills
    // in, so everything downstream already knows what to do with them.
    //
    // A run owns its vertices outright: the dedupe table is cleared whenever the
    // run changes, so each part is a contiguous block and the boundary between
    // two parts is a seam rather than a shared edge. That costs a duplicated
    // vertex along each seam and buys the thing a part has to have, which is
    // being separable at all.
    MeshPart run;
    bool run_open = false;
    auto close_run = [&]() {
        if (!run_open) return;
        run.vertex_count = static_cast<uint32_t>(out.vertices.size()) - run.first_vertex;
        if (run.vertex_count) out.parts.push_back(run);
        run_open = false;
    };
    auto open_run = [&](const std::string& group, const std::string& material) {
        if (run_open && run.group == group && run.material == material) return;
        close_run();
        MeshPart fresh;
        fresh.first_vertex = static_cast<uint32_t>(out.vertices.size());
        fresh.group = group;
        fresh.material = material;
        run = std::move(fresh);
        run_open = true;
        unique.clear();
    };
    std::string group, material;

    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;

        std::istringstream stream(line);
        std::string tag;
        stream >> tag;

        if (tag == "o") {
            // `o` names the part. `g` is deliberately ignored: an exporter uses
            // it for the material run inside a part as often as for the part
            // itself, and taking both would split one object into several.
            group = RestOfLine(stream);
            open_run(group, material);
        } else if (tag == "usemtl") {
            material = RestOfLine(stream);
            open_run(group, material);
        } else if (tag == "v") {
            float x = 0, y = 0, z = 0;
            stream >> x >> y >> z;
            positions.insert(positions.end(), {x, y, z});
        } else if (tag == "vt") {
            float u = 0, v = 0;
            stream >> u >> v;
            uvs.insert(uvs.end(), {u, v});
        } else if (tag == "vn") {
            float x = 0, y = 0, z = 0;
            stream >> x >> y >> z;
            normals.insert(normals.end(), {x, y, z});
        } else if (tag == "f") {
            std::vector<uint32_t> face;
            std::string token;
            while (stream >> token) {
                const Key key = ParseFaceVertex(token, positions.size() / 3, uvs.size() / 2,
                                                normals.size() / 3);
                if (key.position < 0 ||
                    static_cast<size_t>(key.position) * 3 + 2 >= positions.size()) {
                    continue;
                }

                auto it = unique.find(key);
                if (it == unique.end()) {
                    MeshVertex vertex;
                    vertex.px = positions[key.position * 3 + 0];
                    vertex.py = positions[key.position * 3 + 1];
                    vertex.pz = positions[key.position * 3 + 2];
                    if (key.uv >= 0 && static_cast<size_t>(key.uv) * 2 + 1 < uvs.size()) {
                        vertex.u = uvs[key.uv * 2 + 0];
                        // .obj UVs run bottom-up, the game samples top-down.
                        vertex.v = 1.0f - uvs[key.uv * 2 + 1];
                    }
                    if (key.normal >= 0 &&
                        static_cast<size_t>(key.normal) * 3 + 2 < normals.size()) {
                        vertex.nx = normals[key.normal * 3 + 0];
                        vertex.ny = normals[key.normal * 3 + 1];
                        vertex.nz = normals[key.normal * 3 + 2];
                    }
                    it = unique.emplace(key, static_cast<uint32_t>(out.vertices.size())).first;
                    out.vertices.push_back(vertex);
                }
                face.push_back(it->second);
            }

            // Fan-triangulate whatever polygon came in.
            for (size_t i = 2; i < face.size(); ++i) {
                out.indices.push_back(face[0]);
                out.indices.push_back(face[i - 1]);
                out.indices.push_back(face[i]);
            }
        }
    }

    close_run();
    DropNonFinite(out);

    if (out.vertices.empty() || out.indices.empty()) {
        error = "no geometry in " + path.filename().string();
        return false;
    }
    return true;
}

namespace {

// Welds every vertex that lands in the same cell of a `resolution`^3 grid,
// averaging what falls together, then rebuilds the triangles and throws away
// the ones that collapsed onto an edge or a point.
//
// Vertices from different primitives never weld to each other, however close
// they sit. Once the textures have been packed into an atlas each primitive owns
// one square of it, and averaging the UVs of a face vertex with a jacket vertex
// that happens to share a grid cell lands the result between the two squares --
// on a model decimated hard enough, a fifth of the triangles end up straddling
// cells and sampling whatever is next door. Keeping the primitives apart also
// preserves the seams the model was built with, which is what those boundaries
// are.
Mesh ClusterMesh(const Mesh& mesh, int resolution) {
    float min[3], max[3];
    mesh.Bounds(min, max);

    float extent = 0.0f;
    for (int i = 0; i < 3; ++i) extent = std::max(extent, max[i] - min[i]);
    if (extent <= 0.0f) return mesh;

    const float cell = extent / static_cast<float>(resolution);

    std::vector<int> island(mesh.vertices.size(), 0);
    for (size_t p = 0; p < mesh.parts.size(); ++p) {
        const MeshPart& part = mesh.parts[p];
        const uint32_t end = std::min<uint32_t>(part.first_vertex + part.vertex_count,
                                                static_cast<uint32_t>(island.size()));
        for (uint32_t v = part.first_vertex; v < end; ++v) island[v] = static_cast<int>(p);
    }

    struct Accumulator {
        uint32_t index = 0;
        int count = 0;
        float px = 0, py = 0, pz = 0;
        float nx = 0, ny = 0, nz = 0;
        float u = 0, v = 0;
    };

    std::map<std::array<int, 4>, Accumulator> cells;
    std::vector<uint32_t> remap(mesh.vertices.size(), 0);

    Mesh out;
    out.joint_bind = mesh.joint_bind;
    out.joint_parent = mesh.joint_parent;
    const bool skinned = mesh.skinned();
    for (size_t i = 0; i < mesh.vertices.size(); ++i) {
        const MeshVertex& vertex = mesh.vertices[i];
        const std::array<int, 4> key = {
            static_cast<int>(std::floor((vertex.px - min[0]) / cell)),
            static_cast<int>(std::floor((vertex.py - min[1]) / cell)),
            static_cast<int>(std::floor((vertex.pz - min[2]) / cell)),
            island[i],
        };

        auto [it, inserted] = cells.emplace(key, Accumulator{});
        if (inserted) {
            it->second.index = static_cast<uint32_t>(out.vertices.size());
            // Position, normal and UV are averaged below; the zone and the colour
            // are the first vertex's.
            out.vertices.push_back(vertex);
            // Weights are not averaged: blending influences of vertices that
            // merely landed in the same cell invents attachments that were
            // never authored. The first one in wins.
            if (skinned) out.skin.push_back(mesh.skin[i]);
        }

        Accumulator& cluster = it->second;
        ++cluster.count;
        cluster.px += vertex.px; cluster.py += vertex.py; cluster.pz += vertex.pz;
        cluster.nx += vertex.nx; cluster.ny += vertex.ny; cluster.nz += vertex.nz;
        cluster.u += vertex.u;   cluster.v += vertex.v;
        remap[i] = cluster.index;
    }

    for (const auto& [key, cluster] : cells) {
        const float inverse = 1.0f / static_cast<float>(cluster.count);
        MeshVertex& vertex = out.vertices[cluster.index];
        vertex.px = cluster.px * inverse;
        vertex.py = cluster.py * inverse;
        vertex.pz = cluster.pz * inverse;
        vertex.u = cluster.u * inverse;
        vertex.v = cluster.v * inverse;

        const float length =
            std::sqrt(cluster.nx * cluster.nx + cluster.ny * cluster.ny + cluster.nz * cluster.nz);
        if (length > 1e-6f) {
            vertex.nx = cluster.nx / length;
            vertex.ny = cluster.ny / length;
            vertex.nz = cluster.nz / length;
        } else {
            vertex.nx = vertex.nz = 0.0f;
            vertex.ny = 1.0f;
        }
    }

    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const uint32_t a = remap[mesh.indices[i]];
        const uint32_t b = remap[mesh.indices[i + 1]];
        const uint32_t c = remap[mesh.indices[i + 2]];
        if (a == b || b == c || a == c) continue;
        out.indices.insert(out.indices.end(), {a, b, c});
    }

    return out;
}

}  // namespace

bool SimplifyMeshToFit(Mesh& mesh, size_t max_vertices, size_t max_indices) {
    if (mesh.vertices.size() <= max_vertices && mesh.indices.size() <= max_indices) return true;

    // Finer grids keep more vertices, so search for the finest one that fits.
    Mesh best;
    bool found = false;
    int low = 2, high = 256;
    while (low <= high) {
        const int middle = low + (high - low) / 2;
        Mesh candidate = ClusterMesh(mesh, middle);
        if (candidate.vertices.size() <= max_vertices &&
            candidate.indices.size() <= max_indices && !candidate.indices.empty()) {
            best = std::move(candidate);
            found = true;
            low = middle + 1;
        } else {
            high = middle - 1;
        }
    }

    if (!found) return false;
    mesh = std::move(best);
    return true;
}

void FitMeshToBox(Mesh& mesh, const float target_min[3], const float target_max[3]) {
    if (mesh.vertices.empty()) return;

    float min[3], max[3];
    mesh.Bounds(min, max);

    const float source_height = max[1] - min[1];
    const float target_height = target_max[1] - target_min[1];
    if (source_height <= 1e-6f || target_height <= 1e-6f) return;
    const float scale = target_height / source_height;

    const float source_center[3] = {(min[0] + max[0]) * 0.5f, min[1], (min[2] + max[2]) * 0.5f};
    const float target_center[3] = {(target_min[0] + target_max[0]) * 0.5f, target_min[1],
                                    (target_min[2] + target_max[2]) * 0.5f};

    for (auto& vertex : mesh.vertices) {
        vertex.px = (vertex.px - source_center[0]) * scale + target_center[0];
        vertex.py = (vertex.py - source_center[1]) * scale + target_center[1];
        vertex.pz = (vertex.pz - source_center[2]) * scale + target_center[2];
    }
    for (size_t j = 0; j + 2 < mesh.joint_bind.size(); j += 3) {
        for (int i = 0; i < 3; ++i) {
            mesh.joint_bind[j + i] =
                (mesh.joint_bind[j + i] - source_center[i]) * scale + target_center[i];
        }
    }
}

void TransformMesh(Mesh& mesh, float yaw, float pitch, float roll, float scale) {
    const float to_radians = 3.14159265358979323846f / 180.0f;
    const float cy = std::cos(yaw * to_radians), sy = std::sin(yaw * to_radians);
    const float cp = std::cos(pitch * to_radians), sp = std::sin(pitch * to_radians);
    const float cr = std::cos(roll * to_radians), sr = std::sin(roll * to_radians);

    auto apply = [&](float& x, float& y, float& z, bool translate) {
        float ax = x, ay = y, az = z;
        float bx = ax * cy + az * sy, by = ay, bz = -ax * sy + az * cy;   // yaw, about Y
        float cx = bx, cyv = by * cp - bz * sp, cz = by * sp + bz * cp;   // pitch, about X
        float dx = cx * cr - cyv * sr, dy = cx * sr + cyv * cr, dz = cz;  // roll, about Z
        const float factor = translate ? scale : 1.0f;
        x = dx * factor; y = dy * factor; z = dz * factor;
    };

    for (auto& vertex : mesh.vertices) {
        apply(vertex.px, vertex.py, vertex.pz, true);
        apply(vertex.nx, vertex.ny, vertex.nz, false);
    }
    for (size_t j = 0; j + 2 < mesh.joint_bind.size(); j += 3) {
        apply(mesh.joint_bind[j], mesh.joint_bind[j + 1], mesh.joint_bind[j + 2], true);
    }
}

// Slides a wheel out along its axle until its face meets the shipped wheel's.
//
// X is the axle: every shipped rim measures half a unit across it against a full
// unit of diameter. What the box does not say is that the wheel is not centred in
// it -- the hub and spokes sit between about -0.25 and -0.15, and the only thing
// out at +0.25 is the thin lip where the barrel ends. Measured across fourteen of
// them the hub is at negative X every time, from -0.02 on a flat face to -0.30 on
// a deep dish. So centring a replacement in the box, which is what fitting does,
// buries a bare rim half a unit inside the tyre.
//
// A deep dish can put the hub behind the midpoint. For one-sided spokes
// the winding tells us which end faces out, even on a wheel with no hub.
void AlignMeshToAxle(Mesh& mesh, float target_min_x) {
    if (mesh.vertices.empty()) return;

    float min[3], max[3];
    mesh.Bounds(min, max);
    const auto radius = [](const MeshVertex& v) { return std::hypot(v.py, v.pz); };
    float outer = 0;
    for (const auto& v : mesh.vertices) outer = std::max(outer, radius(v));

    // Measure projected area between the hub and barrel. Counting triangles
    // instead would give small bevels more say than a broad spoke.
    double positive = 0, negative = 0, positive_x = 0, negative_x = 0;
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        if (mesh.indices[i] >= mesh.vertices.size() || mesh.indices[i + 1] >= mesh.vertices.size() ||
            mesh.indices[i + 2] >= mesh.vertices.size()) continue;
        const auto& a = mesh.vertices[mesh.indices[i]];
        const auto& b = mesh.vertices[mesh.indices[i + 1]];
        const auto& c = mesh.vertices[mesh.indices[i + 2]];
        const float r = (radius(a) + radius(b) + radius(c)) / 3;
        if (r < outer * 0.30f || r > outer * 0.70f) continue;
        const float area = (b.py - a.py) * (c.pz - a.pz) - (b.pz - a.pz) * (c.py - a.py);
        const double x = (a.px + b.px + c.px) / 3;
        if (area > 0) {
            positive += area;
            positive_x += area * x;
        } else {
            negative -= area;
            negative_x -= area * x;
        }
    }

    bool flip;
    float dish = 0;
    if (std::max(positive, negative) > 9 * std::min(positive, negative) &&
        positive + negative > 0.1 * outer * outer) {
        flip = positive > negative;
        dish = flip ? max[0] - static_cast<float>(positive_x / positive)
                    : static_cast<float>(negative_x / negative) - min[0];
    } else {
        // Closed spokes show both sides. Keep the hub end on the outside.
        double sum = 0;
        size_t count = 0;
        for (const auto& v : mesh.vertices) {
            if (radius(v) > outer * 0.25f) continue;
            sum += v.px;
            ++count;
        }
        flip = count && sum / count > (min[0] + max[0]) * 0.5f;
    }
    if (flip) {
        TransformMesh(mesh, 180.0f, 0.0f, 0.0f, 1.0f);
        mesh.Bounds(min, max);
    }
    // A face behind the axle centre runs through the brake. Bring it halfway
    // from the lip to the centre, keeping both ends of the barrel in place.
    const float width = max[0] - min[0];
    if (target_min_x < 0 && dish >= -target_min_x && width - dish > 1e-6f) {
        const float depth = -target_min_x * 0.5f;
        const float front = depth / dish;
        const float back = (width - depth) / (width - dish);
        for (auto& v : mesh.vertices) {
            const float x = v.px - min[0];
            const float scale = x <= dish ? front : back;
            v.px = min[0] + depth + (x - dish) * scale;
            v.nx /= scale;
            const float length = std::hypot(v.nx, v.ny, v.nz);
            if (length > 0) {
                v.nx /= length;
                v.ny /= length;
                v.nz /= length;
            }
        }
    }
    for (auto& vertex : mesh.vertices) vertex.px += target_min_x - min[0];
}

void SplitRimZones(Mesh& mesh, float hub, float lip) {
    if (mesh.vertices.empty() || mesh.skinned()) return;

    float min[3], max[3];
    mesh.Bounds(min, max);
    int axle = 0;
    for (int axis = 1; axis < 3; ++axis) {
        if (max[axis] - min[axis] < max[axle] - min[axle]) axle = axis;
    }
    const int a = (axle + 1) % 3, b = (axle + 2) % 3;
    const float centre_a = (min[a] + max[a]) * 0.5f, centre_b = (min[b] + max[b]) * 0.5f;
    const auto radius = [&](const MeshVertex& vertex) {
        const float position[3] = {vertex.px, vertex.py, vertex.pz};
        return std::hypot(position[a] - centre_a, position[b] - centre_b);
    };
    float outer = 0.0f;
    for (const MeshVertex& vertex : mesh.vertices) outer = std::max(outer, radius(vertex));
    if (outer <= 0.0f) return;

    std::map<std::pair<uint32_t, int>, uint32_t> doubled;
    for (size_t first = 0; first + 2 < mesh.indices.size(); first += 3) {
        float share = 0.0f;
        for (size_t corner = 0; corner < 3; ++corner) {
            share += radius(mesh.vertices[mesh.indices[first + corner]]);
        }
        share /= 3.0f * outer;
        const int zone = share >= lip ? 2 : share <= hub ? 1 : 0;
        for (size_t corner = 0; corner < 3; ++corner) {
            const uint32_t index = mesh.indices[first + corner];
            if (mesh.vertices[index].zone < 0) {
                mesh.vertices[index].zone = static_cast<int8_t>(zone);
            }
            if (mesh.vertices[index].zone == zone) continue;
            const auto added =
                doubled.emplace(std::make_pair(index, zone),
                                static_cast<uint32_t>(mesh.vertices.size()));
            if (added.second) {
                MeshVertex copy = mesh.vertices[index];
                copy.zone = static_cast<int8_t>(zone);
                mesh.vertices.push_back(copy);
            }
            mesh.indices[first + corner] = added.first->second;
        }
    }
}

}  // namespace mc::modloader

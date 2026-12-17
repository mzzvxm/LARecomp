#pragma once
// ===========================================================================
// LARecomp city pack -- the materials of the hit data
// ===========================================================================
// A sector's shader group has one instance of an effect for each material; the hit data makes ONE GLOBAL TABLE of them (material 0 is the default surface), so that a run of
// any sector names its material by one number. A material is (shader, texture, parameters): the same wall texture under two presets is two materials, two sectors that use one
// instance's values share one. What a material says is made from the instance's parameters (hit_params.h) through the raster G-buffer's own rules (src/gpu/gbuffer_material.h, part
// 1 of the material channel), so that a reflected wall has the class and gloss the wall has on screen:
//
//   word        the G-buffer's material word + the metal byte (city_hit_format.h): the CLASS and the SSR flag from the group's row (kGroupRows: "x" + the group's name), the smoothness
//               from SpecularExponent through the same formula and the same bank (the day city shaders are lit per vertex: the vertex shader's exponent, c73 ...; the others by their
//               PSMultiLight's: GlossBank, GlossSmoothness), the class default where there is no exponent, the lit weight from the class (0 for what glows), kWordFlagAlphaCovered
//               for the alpha tested ones (the pack's class), the metal byte of the group's family (kFamilyRows, else the class's DefaultMetal; a texture row may change it)
//   texture     the DIFFUSE texture's file name: DiffuseSampler, or DiffuseSamplerA (the terrain and the grass have no DiffuseSampler); resolved, seen from the dictionary of the sector
//               the shader is in, to a picture (an index in the texture table) and the guest KEY of the dictionary entry it came from, by the HitTextureSource (below), which package
//               H2's texture set implements (texture_set.h; hit_texture_adapter.h joins them). The key is per ENTRY (the same picture sits in several sectors' dictionaries under
//               different guest keys), so two sectors that use one shader instance with one texture name can have two materials: the key is part of a material's identity.
//   tint        the flat colour of the materials that have one: DiffuseColor (CityGrimeMetalTint ...), TintColor, WindowTintColor, and for a glowing tint NightColor, else DayColor;
//               (1, 1, 1) otherwise
// emissive: use NeonIntensity or NightIntensity for glowing presets, or 1 if neither exists. A per-texture row can also mark a material emissive (class=emissive or a lit
//               weight under 1: "lights itself": the lit windows of a night) 1 x (1 - the lit weight), the row's way of saying which textures are lit at night (R7)
//   glow kind   what a glowing material's glow follows (city_hit_format.h kGlow*): a street lamp's lens the street lamps' schedule, a traffic signal always, everything else the night curve
//   average     tint x the diffuse texture's mean colour where the texture resolved, tint x 0.5 where it has a texture that did not resolve, the tint alone where it has none; a road's
//               diffuse (GroupGreyInRed: CityRoad, CityTunnelRoad) is (grey, specular mask, nothing), so its average is tint x the mean RED as a grey (the mean of all three
//               channels made a green or orange road, and the hit shading's lime band along the lower half of the ray traced car paint)
//
// The raster and hit paths share ApplyTextureRow. A row in gbuffer_materials.h is keyed by the base level's XXH3-64 hash and can set class, roughness, metalness, SSR and lit weight.
// Without table rows, the pack stores the material defaults. The runtime can apply updated rows
// itself when the files change (the key is in the record).
// ===========================================================================

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "citypack/city_hit_format.h"
#include "citypack/pack_format.h"
#include "citypack/sector_parse.h"
#include "gpu/gbuffer_material.h"
#include "gpu/gbuffer_materials.h"
#include "os/file_replace.h"

namespace larecomp::citypack {

// What makes a material (the key of the global table).
struct MaterialDef {
  uint32_t word = PackMaterialWord(38, 1, 0, 255, 0);  // HitMaterial's default: smoothness 0.15, class world, lit
  float tint[3] = {1.0f, 1.0f, 1.0f};
  float emissive = 0.0f;
  uint8_t glow_kind = 0;  // kGlow* (only where emissive > 0)
  std::string texture;  // the diffuse texture's file name as the resource has it ("wall_brick_01.dds"), "" none
  uint32_t picture = kNoTexture;  // the texture source's answer for `texture`: the picture (an index in its table); kNoTexture: none, or not found
  uint64_t texture_key = 0;       // ... and the guest key of the dictionary entry (HitMaterial::key)
  bool flat_colour = false;  // no texture and the tint is the colour of the surface
  bool grey_in_red = false;  // the diffuse texture is packed (grey, specular mask): the road shaders (GroupGreyInRed); its albedo is the red channel as a grey
  uint32_t shader_hash = 0;  // rage hash of "<group>/<preset>" (the pack's runs carry the same number)

  // The canonical text of every field above: two defs are one material when their keys are equal.
  std::string Key() const;
};

// How a def was made (the census counts these).
struct MaterialFacts {
  bool group_known = false;   // the group has a row in the class table
  bool gloss_pixel = false;   // the smoothness is from the pixel shader's SpecularExponent
  bool gloss_vertex = false;  // ... from the vertex shader's
  bool has_exponent = false;  // the instance has a SpecularExponent
  bool no_params = false;     // the instance's parameters could not be read
};

// What the glow of a shader group follows (lowercase compare of the group's name: "CityLampGlassTint" a lens, "PropTrafficSignal" always, any other neon, sign or interior the night curve).
uint32_t GlowKindOfGroup(std::string_view group);

// The glow left after applying a per-texture material row: a glowing class keeps its scale (1 if it had none), and a lit weight under 1 on any other class
// gives (1 - lit) at least, anything else does not glow. `kind` is kept for a material that glowed already and is the night curve for the ones the row made glow.
struct RowGlow {
  float emissive = 0.0f;
  uint8_t kind = 0;
};
RowGlow GlowAfterRow(uint32_t word, float emissive_before, uint8_t kind_before);

// The def of a shader instance: `names` has the group, the preset and the parameters (ParseSector with read_shader_params); `base_class` is the pack's class of the geometry
// (ClassifyShader), which decides the alpha flag and the interior class. A null `names` or an instance without parameters gives the class's words and no texture.
MaterialDef MaterialFromShader(const ShaderNames* names, MaterialClass base_class, MaterialFacts* facts);

// The global table: material 0 is the default; Add returns the number of an equal material that is there, or makes a new one.
class MaterialSet {
 public:
  MaterialSet();
  uint32_t Add(const MaterialDef& def);
  const std::vector<MaterialDef>& defs() const { return defs_; }
  size_t size() const { return defs_.size(); }

 private:
  std::vector<MaterialDef> defs_;
  std::unordered_map<std::string, uint32_t> index_;
};

// ---------------------------------------------------------------------------
// the texture source (package H2's texture set is one: hit_texture_adapter.h)
// ---------------------------------------------------------------------------

// The dictionaries a texture name is seen from (texture_set.h of package H2 numbers them the same way; hit_texture_adapter.h checks it at compile time): the common dictionary,
// the far level of detail's, and each sector's own, in the city table's order.
inline constexpr uint32_t kHitDictionaryCommon = 0;
inline constexpr uint32_t kHitDictionaryLod = 1;
constexpr uint32_t HitDictionaryOfSector(uint32_t sector_index) { return 2u + sector_index; }

// What a texture name is in one dictionary: the picture (an index in the source's table) and the guest key of the entry the name resolved to (the XXH3-64 of the base level's storage:
// the key used in the per-texture material table and texture dumps). kNoTexture means no dictionary has the name.
struct TextureEntry {
  uint32_t picture = kNoTexture;
  uint64_t key = 0;
  bool found() const { return picture != kNoTexture; }
};

class HitTextureSource {
 public:
  virtual ~HitTextureSource() = default;
  // What the stamp keeps of the source's rules (its version): another identity makes the hit pack stale. "none" for no source.
  virtual std::string Identity() const { return "none"; }
  // The name `file_name` ("wall_brick_01.dds", as the shader instance has it) as seen from `dictionary`, with the source's fallbacks (the sector's own dictionary, then the common one).
  virtual TextureEntry Resolve(uint32_t dictionary, std::string_view file_name) const {
    (void)dictionary;
    (void)file_name;
    return TextureEntry();
  }
  // The HitTexture records the hit file's texture section holds (a TextureEntry::picture is a position in it), and the linear mean colour of a picture (false: not known).
  virtual const std::vector<HitTexture>& Table() const {
    static const std::vector<HitTexture> none;
    return none;
  }
  virtual bool Average(uint32_t picture, float rgb[3]) const {
    (void)picture;
    (void)rgb;
    return false;
  }
  // Called once the hit file is in place: write the texture file (kTexFileName) with `hit_table_hash` (HitHeader::table_hash) in its header. `move` (may be null) carries the build's
  // stop (`move->cancelled`, which the write looks at often: a close does not wait for the whole file) and the hooks of the move into place. A write that was stopped returns false and
  // leaves no file of its own.
  virtual bool Finish(const std::filesystem::path& texture_file, uint64_t hit_table_hash, std::string* error, const larecomp::os::MoveHooks* move = nullptr) {
    (void)texture_file;
    (void)hit_table_hash;
    (void)error;
    (void)move;
    return true;
  }
};

// ---------------------------------------------------------------------------
// the finished table
// ---------------------------------------------------------------------------

struct FinalizeStats {
  uint32_t texture_names = 0;        // distinct diffuse texture names
  uint32_t names_resolved = 0;       // ... some material's name resolved (in the dictionary of the sector it is used in)
  uint32_t materials_textured = 0;   // materials that have a texture name
  uint32_t materials_unresolved = 0; // ... whose texture did not resolve (the average stands)
  uint32_t rows_applied = 0;         // materials a texture material table row changed
  uint32_t rows_glow_on = 0;         // ... that a row made glow (class emissive, or a lit weight under 1): the lit windows
  uint32_t rows_glow_off = 0;        // ... whose glow a row took away
  std::vector<std::string> unresolved_names;  // the first few
  // Material table: (the entry key = the XXH3-64 content hash, the diffuse file's stem) of every textured material whose texture resolved, in material order, for the census tool's name list (the retail
  // game's console builds strip the runtime names of the city's textures, but the city's shader instances name them: gbuffer_materials/census_merge.py --names). Repeats are not removed here.
  std::vector<std::pair<uint64_t, std::string>> texture_keys;
};

// The records: `set`'s defs turned into HitMaterial (texture index, key and average from the defs' resolved pictures and the source's means; the rows applied when `rows` is given) and
// the texture records (the source's table; empty without a source).
bool FinalizeMaterials(const MaterialSet& set, const HitTextureSource* textures, const mcla::gpu::gbuffer::TextureTable* rows, std::vector<HitMaterial>* materials, std::vector<HitTexture>* table,
                       FinalizeStats* stats, std::string* error);

// The per-texture material files (HitBuildRequest::texture_rows) are read in order into one table. The stamp uses a hash of their bytes, or 0 if there are none. Missing files are
// skipped, bad rows are counted in `bad_rows`.
bool LoadTextureRows(const std::vector<std::filesystem::path>& files, mcla::gpu::gbuffer::TextureTable* table, uint64_t* hash, size_t* bad_rows);

}  // namespace larecomp::citypack

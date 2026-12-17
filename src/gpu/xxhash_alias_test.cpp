// Check of how the renderer hashes the structs it uses as cache keys, and of the insert that follows a lookup (xxhash_inline.h,
// cache_insert.h). A program of its own: it needs no renderer, no ReXGlue and no GPU, and exits 0 when every check holds.
//
//   cmake --build <build dir> --target larecomp_xxhash_alias_test     (src/gpu/CMakeLists.txt)
//   <build dir>/src/gpu/larecomp_xxhash_alias_test  (exit 0 = passed)
// Build it with optimisation (Release, -O2, ThinLTO as the game has it): in a build that inlines nothing the fault cannot show.
//
// The bug it covers: xxHash read its input through typed unaligned 64-bit loads on GNU-style compilers (clang for MinGW, clang and
// gcc on Linux). The framebuffer cache hashes a key of pointers and 32-bit integers with XXH3_64bits(&key, sizeof(key)); the optimiser,
// free to assume those loads do not see the key's typed stores (strict aliasing), hashed the same key differently in the lookup and in
// the insert after it. The lookup missed every time, a framebuffer was made for a key the map held, the insert kept the old one and
// destroyed the new one, and Framebuffer() returned the destroyed one: the first 3D frame crashed in the driver on MinGW ThinLTO builds.
//
// What it checks, on a key that is FramebufferKey's twin (same members, same order, same fill code as EdramTargets::Framebuffer):
//   1. xxHash reads through memcpy (the static_assert below, and the header's own refusal of anything else);
//   2. the hash the lookup computes is the hash of the key's bytes, and changes when any one field changes;
//   3. a cache shaped like Framebuffer() makes one object per distinct key and always hands out the object it holds;
//   4. cache_insert::Held hands out the held object when the insert finds the key already there, and the shape it replaced
//      (a pointer taken from the new object before the insert) hands out a dead one in that case.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <set>
#include <unordered_map>

#include "cache_insert.h"
#include "xxhash_inline.h"

static_assert(XXH_FORCE_MEMORY_ACCESS == 0, "the renderer's xxHash must read through memcpy: see xxhash_inline.h");

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAIL: %s\n", what);
  }
}

// Objects a cache hands out, with a record of which are alive (a pointer is compared, never read once the object is gone).
std::set<const void*> g_live;
int g_made = 0;

struct Object {
  int id;
  explicit Object(int i) : id(i) {
    g_live.insert(this);
    ++g_made;
  }
  Object(const Object&) = delete;
  Object& operator=(const Object&) = delete;
  ~Object() { g_live.erase(this); }
};
bool Alive(const void* p) { return g_live.count(p) != 0; }

struct Target {
  uint32_t generation = 1;
};
struct Extra {
  int unused = 0;
};

// The twin of EdramTargets::FramebufferKey (edram.h): the same members in the same order, and the same hash.
struct Key {
  const Target* targets[5] = {};
  const Extra* extras[3] = {};
  uint32_t generations[5] = {};
  uint32_t color_count = 0;
  uint32_t extra_count = 0;
  uint32_t extra_generation = 0;
  uint32_t reserved[2] = {};
  bool operator==(const Key& o) const {
    if (color_count != o.color_count || extra_count != o.extra_count || extra_generation != o.extra_generation) {
      return false;
    }
    for (uint32_t i = 0; i < 5; ++i) {
      if (targets[i] != o.targets[i] || generations[i] != o.generations[i]) {
        return false;
      }
    }
    for (uint32_t i = 0; i < 3; ++i) {
      if (extras[i] != o.extras[i]) {
        return false;
      }
    }
    return true;
  }
};
static_assert(sizeof(Key) == 104, "the twin of FramebufferKey: eight pointers, five generations, the counts");

struct KeyHash {
  size_t operator()(const Key& k) const { return size_t(XXH3_64bits(&k, sizeof(k))); }
};

constexpr uint32_t kMaxExtraColors = 4;

// EdramTargets::Framebuffer's key code, line for line.
Key MakeKey(Target* const* colors, uint32_t color_count, Target* depth, const Extra* const* extras, uint32_t extra_count,
            uint32_t extras_generation) {
  const uint32_t colors_used = std::min(color_count, kMaxExtraColors);
  const uint32_t extras_used = extras ? std::min(std::min(extra_count, kMaxExtraColors - colors_used), 3u) : 0u;
  Key key;
  key.color_count = color_count;
  key.extra_count = extras_used;
  key.extra_generation = extras_used ? extras_generation : 0;
  for (uint32_t i = 0; i < extras_used; ++i) {
    key.extras[i] = extras[i];
  }
  for (uint32_t i = 0; i < colors_used; ++i) {
    key.targets[i] = colors[i];
    key.generations[i] = colors[i] ? colors[i]->generation : 0;
  }
  key.targets[4] = depth;
  key.generations[4] = depth ? depth->generation : 0;
  return key;
}

// The hash of the key's bytes taken the way that cannot be misread: copied to a buffer and hashed by a function the optimiser cannot see into.
#if defined(__GNUC__)
__attribute__((noinline))
#endif
uint64_t HashOfBytes(const unsigned char* bytes, size_t size) {
  return uint64_t(XXH3_64bits(bytes, size));
}
uint64_t HashOfKeyBytes(const Key& key) {
  unsigned char copy[sizeof(Key)];
  std::memcpy(copy, &key, sizeof(copy));
  return HashOfBytes(copy, sizeof(copy));
}

// Hashed where the lookup hashes it (built by the fill code, hashed in the same function):
uint64_t LookupHash(Target* const* colors, uint32_t color_count, Target* depth, const Extra* const* extras,
                    uint32_t extra_count, uint32_t extras_generation) {
  const Key key = MakeKey(colors, color_count, depth, extras, extra_count, extras_generation);
  return uint64_t(KeyHash{}(key));
}
uint64_t BytesHash(Target* const* colors, uint32_t color_count, Target* depth, const Extra* const* extras,
                   uint32_t extra_count, uint32_t extras_generation) {
  return HashOfKeyBytes(MakeKey(colors, color_count, depth, extras, extra_count, extras_generation));
}

// A cache shaped like EdramTargets::Framebuffer(): find, make on a miss, insert, hand out.
struct Cache {
  std::unordered_map<Key, std::unique_ptr<Object>, KeyHash> map;

  Object* Get(Target* const* colors, uint32_t color_count, Target* depth, const Extra* const* extras = nullptr,
              uint32_t extra_count = 0, uint32_t extras_generation = 0) {
    const Key key = MakeKey(colors, color_count, depth, extras, extra_count, extras_generation);
    auto it = map.find(key);
    if (it != map.end()) {
      return it->second.get();
    }
    auto made = std::make_unique<Object>(int(map.size()));
    return mcla::gpu::cache_insert::Held(map, key, std::move(made));
  }
};

void CheckHashReadsEveryField() {
  static Target a, b, c, d, depth, depth2;
  static Extra x, y;
  Target* c1[1] = {&a};
  Target* c2[2] = {&a, &b};
  Target* c3[3] = {&a, &b, &c};
  Target* c4[4] = {&a, &b, &c, &d};
  const Extra* e1[1] = {&x};
  const Extra* e2[2] = {&x, &y};
  struct Case {
    const char* name;
    Target* const* colors;
    uint32_t count;
    Target* depth;
    const Extra* const* extras;
    uint32_t extra_count;
    uint32_t extras_gen;
  };
  const Case cases[] = {
      {"one colour", c1, 1, nullptr, nullptr, 0, 0},
      {"two colours and depth", c2, 2, &depth, nullptr, 0, 0},
      {"two colours, other depth", c2, 2, &depth2, nullptr, 0, 0},
      {"three colours", c3, 3, nullptr, nullptr, 0, 0},
      {"four colours", c4, 4, nullptr, nullptr, 0, 0},
      {"depth only", nullptr, 0, &depth, nullptr, 0, 0},
      {"one colour and an extra", c1, 1, nullptr, e1, 1, 7},
      {"one colour and two extras", c1, 1, nullptr, e2, 2, 7},
      {"one colour and two extras, other generation", c1, 1, nullptr, e2, 2, 8},
  };
  std::set<uint64_t> seen;
  for (const Case& k : cases) {
    const uint64_t lookup = LookupHash(k.colors, k.count, k.depth, k.extras, k.extra_count, k.extras_gen);
    const uint64_t bytes = BytesHash(k.colors, k.count, k.depth, k.extras, k.extra_count, k.extras_gen);
    char what[160];
    std::snprintf(what, sizeof(what), "the lookup's hash is the hash of the key's bytes (%s)", k.name);
    Check(lookup == bytes, what);
    seen.insert(bytes);
  }
  Check(seen.size() == sizeof(cases) / sizeof(cases[0]), "every colour, depth, extra and generation changes the hash");

  // The generation of a target in the key.
  a.generation = 1;
  const uint64_t gen1 = LookupHash(c1, 1, nullptr, nullptr, 0, 0);
  a.generation = 2;
  const uint64_t gen2 = LookupHash(c1, 1, nullptr, nullptr, 0, 0);
  a.generation = 1;
  Check(gen1 != gen2, "a target's generation changes the hash");
}

void CheckCacheMakesOneObjectPerKey() {
  static Target a, b, c, depth;
  Target* c1[1] = {&a};
  Target* c2[2] = {&a, &b};
  Target* c3[3] = {&a, &b, &c};
  g_made = 0;
  {
    Cache cache;
    bool all_live = true;
    bool same = true;
    for (int round = 0; round < 6; ++round) {
      Object* f1 = cache.Get(c1, 1, nullptr);
      Object* f2 = cache.Get(c2, 2, &depth);
      Object* f3 = cache.Get(nullptr, 0, &depth);
      Object* f4 = cache.Get(c3, 3, nullptr);
      Object* f5 = cache.Get(c1, 1, nullptr);
      all_live = all_live && Alive(f1) && Alive(f2) && Alive(f3) && Alive(f4) && Alive(f5);
      same = same && f1 == f5;
    }
    Check(all_live, "every framebuffer the cache hands out is alive");
    Check(same, "the same key gives the same framebuffer");
    Check(cache.map.size() == 4, "one entry per distinct key");
    Check(g_made == 4, "one framebuffer made per distinct key (a lookup that misses a held key makes another)");
  }
  Check(g_live.empty(), "no framebuffer outlives the cache");
}

void CheckHeldHandsOutTheHeldObject() {
  using mcla::gpu::cache_insert::Held;
  struct Map {
    std::unordered_map<int, std::unique_ptr<Object>> m;
  };
  g_made = 0;
  Map map;
  bool inserted = false;

  Object* first = Held(map.m, 1, std::make_unique<Object>(100), &inserted);
  Check(inserted, "a free key takes the offered object");
  Check(first && first->id == 100 && Alive(first), "a free key hands out the offered object");

  Object* again = Held(map.m, 1, std::make_unique<Object>(200), &inserted);
  Check(!inserted, "a held key does not take the offered object");
  Check(again == first, "a held key hands out the object the map holds");
  Check(Alive(again) && again->id == 100, "the object handed out for a held key is alive and is the first one");
  Check(map.m.size() == 1, "the map holds one entry");
  Check(g_live.size() == 1, "the offered object is not kept anywhere once the insert has refused it");

  // The shape this replaced: the pointer taken from the new object, then the insert.
  auto old_shape = [&](int key, std::unique_ptr<Object> made) {
    Object* raw = made.get();
    map.m.emplace(key, std::move(made));
    return raw;
  };
  Object* stale = old_shape(1, std::make_unique<Object>(300));
  Check(!Alive(stale), "control: the old shape hands out a dead object when the key is already held");

  Object* second = Held(map.m, 2, std::make_unique<Object>(400));
  Check(second && Alive(second) && second->id == 400 && map.m.size() == 2, "a different key is stored beside the first");
  map.m.clear();
  Check(g_live.empty(), "everything is released with the map");
}

}  // namespace

int main() {
  CheckHashReadsEveryField();
  CheckCacheMakesOneObjectPerKey();
  CheckHeldHandsOutTheHeldObject();
  std::printf("xxhash alias test: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}

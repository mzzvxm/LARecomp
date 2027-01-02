// The text pool of the game's UI movies: a movie whose pool has run out is given more blocks, where the game stops with
// "string pool is full". The rules and why are in swf_string_pool_rules.h.
//
// Also the only place that says how full the pools of a movie are: a line once a minute while that changes, one when a
// pool is given more blocks, one when a movie goes, and a line in the crash report.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include "swf_string_pool_note.h"
#include "swf_string_pool_rules.h"

#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "settings/immortal.h"
#include "settings/larecomp_settings.h"

#include <rex/kernel/guest_memory.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <chrono>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <vector>

REX_EXTERN(__imp__rex_sub_825EFF20);  // copy a text into the current movie's pool
REX_EXTERN(__imp__rex_sub_825EFE90);  // give one block back
REX_EXTERN(__imp__rex_sub_825EEB40);  // swfCONTEXT: made
REX_EXTERN(__imp__rex_sub_825EED88);  // swfCONTEXT: destroyed
REX_EXTERN(__imp__rex_sub_827206C0);  // a movie file loaded from a path

namespace larecomp::swf_pool {
namespace {

// dword_829019C4: the text pool of the movie being updated.
constexpr uint32_t kCurrentPool = 0x829019C4;
// swfCONTEXT: the movie file, and its pools (capacity and free count at +4 and +6 of each).
constexpr uint32_t kContextFile = 28;
constexpr uint32_t kContextClips = 40;    // 224 bytes each
constexpr uint32_t kContextSmall = 60;    // 8 bytes each
constexpr uint32_t kContextStrings = 104;

struct Movie {
  Book book;
  std::string name;
  std::vector<uint32_t> chunks;  // guest blocks added to the pool, freed with the movie
  std::chrono::steady_clock::time_point logged{};
  uint32_t logged_in_use = ~0u;
  uint32_t logged_cut = 0;
  // Texts made so far, by who asked: a script, a text field given a new text, the game setting a script variable.
  uint32_t by_script = 0;
  uint32_t by_field = 0;
  uint32_t by_game = 0;
};

std::mutex g_mutex;
std::map<uint32_t, Movie> g_movies;        // by the address of the text pool
std::map<uint32_t, std::string> g_files;   // movie file -> the path it was loaded from
uint32_t g_empty = 0;                      // the block of a text that got none

uint32_t Allocate(uint32_t bytes) {
  auto* memory = larecomp::guest::AddressSpace();
  return memory ? memory->SystemHeapAlloc(bytes, 16) : 0;
}

std::string Describe(const uint8_t* base, uint32_t pool, const Movie& movie) {
  const uint32_t context = pool - kContextStrings;
  auto fill = [&](uint32_t at) {
    const uint32_t capacity = Load16(base, context + at + kCapacity);
    const uint32_t free = Load16(base, context + at + kFree);
    return std::to_string(free < capacity ? capacity - free : 0) + " of " + std::to_string(capacity);
  };
  return movie.name + ": text blocks " + std::to_string(InUse(base, pool, movie.book)) + " of " +
         std::to_string(Blocks(base, pool, movie.book)) + " (most " + std::to_string(movie.book.highest) +
         ", made with " + std::to_string(Load16(base, pool + kCapacity)) + ", texts cut " +
         std::to_string(movie.book.cut) + "), clips " + fill(kContextClips) + ", small objects " + fill(kContextSmall) + "; texts made by scripts " +
         std::to_string(movie.by_script) + ", for text fields " + std::to_string(movie.by_field) +
         ", for variables the game set " + std::to_string(movie.by_game);
}

// One more step for a pool that has none free.
bool Grow(uint8_t* base, uint32_t pool, Movie& movie) {
  const uint32_t limit = uint32_t(larecomp::settings::ui_text_pool_limit.Get());
  const uint32_t count = GrowBy(Blocks(base, pool, movie.book), limit);
  if (!count) return false;
  const uint32_t at = Allocate(count * kBlockBytes);
  if (!at) return false;
  movie.chunks.push_back(at);
  AddBlocks(base, pool, movie.book, at, count);
  LARECOMP_APP_INFO("[ui-pools] the text pool was full and got {} more blocks. {}", count, Describe(base, pool, movie));
  return true;
}

}  // namespace
}  // namespace larecomp::swf_pool

// sub_825EFF20(text) -> first block.
extern "C" REX_FUNC(rex_sub_825EFF20) {
  using namespace larecomp::swf_pool;
  const uint32_t text = ctx.r3.u32;
  const uint32_t pool = Load32(base, kCurrentPool);
  const uint32_t caller = uint32_t(ctx.lr);
  std::lock_guard lock(g_mutex);
  if (!larecomp::settings::ui_text_pool_repair.Get()) {
    __imp__rex_sub_825EFF20(ctx, base);
  } else {
    if (!g_empty) {
      g_empty = Allocate(kBlockBytes);
      if (g_empty) std::memset(base + g_empty, 0, kBlockBytes);
    }
    Movie& movie = g_movies[pool];
    const uint32_t cut = movie.book.cut;
    ctx.r3.u64 = MakeText(base, pool, text, movie.book, g_empty, [&] { return Grow(base, pool, movie); });
    if (movie.book.cut != cut && !cut) {
      LARECOMP_APP_WARN("[ui-pools] no blocks left for a text: it is shortened or left empty. {}",
                        pool ? Describe(base, pool, movie) : std::string("no movie is current"));
    }
  }
  if (!pool) return;
  Movie& movie = g_movies[pool];
  // The two callers besides the script interpreter: sub_825FCD58 (a text field's text) and sub_825F0028 (a variable).
  if (caller >= 0x825FCD58 && caller < 0x825FD100) {
    ++movie.by_field;
  } else if (caller >= 0x825F0028 && caller < 0x825F0070) {
    ++movie.by_game;
  } else {
    ++movie.by_script;
  }
  const uint32_t in_use = InUse(base, pool, movie.book);
  if (in_use > movie.book.highest) movie.book.highest = in_use;
  latest.Record(in_use, Blocks(base, pool, movie.book), movie.book.highest, movie.book.cut);
  const auto now = std::chrono::steady_clock::now();
  if (now - movie.logged >= std::chrono::seconds(larecomp::settings::ui_text_pool_log_seconds.Get()) &&
      (in_use != movie.logged_in_use || movie.book.cut != movie.logged_cut)) {
    movie.logged = now;
    movie.logged_in_use = in_use;
    movie.logged_cut = movie.book.cut;
    LARECOMP_APP_INFO("[ui-pools] {}", Describe(base, pool, movie));
  }
}

// sub_825EFE90(block): the block of a text that got none belongs to no pool.
extern "C" REX_FUNC(rex_sub_825EFE90) {
  using namespace larecomp::swf_pool;
  if (g_empty && ctx.r3.u32 == g_empty) return;
  __imp__rex_sub_825EFE90(ctx, base);
}

extern "C" REX_FUNC(rex_sub_825EEB40) {
  using namespace larecomp::swf_pool;
  const uint32_t context = ctx.r3.u32;
  const uint32_t file = ctx.r4.u32;
  // r9: the bytes of text the movie asks for. For tests, a small pool.
  const int32_t items = larecomp::settings::ui_text_pool_blocks.Get();
  if (items > 0) ctx.r9.u64 = uint32_t(items) * kBlockBytes * 3 / 4;  // the constructor divides by 12
  __imp__rex_sub_825EEB40(ctx, base);
  const uint32_t pool = context + kContextStrings;
  std::lock_guard lock(g_mutex);
  Movie& movie = g_movies[pool] = Movie{};
  const auto found = g_files.find(file);
  movie.name = found != g_files.end() ? found->second : "a movie";
  LARECOMP_APP_INFO("[ui-pools] loaded {}", Describe(base, pool, movie));
}

extern "C" REX_FUNC(rex_sub_825EED88) {
  using namespace larecomp::swf_pool;
  const uint32_t pool = ctx.r3.u32 + kContextStrings;
  {
    std::lock_guard lock(g_mutex);
    const auto found = g_movies.find(pool);
    if (found != g_movies.end()) {
      LARECOMP_APP_INFO("[ui-pools] closing {}", Describe(base, pool, found->second));
    }
  }
  // The game's destructor gives the text fields' blocks back, so ours go after it.
  __imp__rex_sub_825EED88(ctx, base);
  std::lock_guard lock(g_mutex);
  const auto found = g_movies.find(pool);
  if (found == g_movies.end()) return;
  if (auto* memory = larecomp::guest::AddressSpace()) {
    for (const uint32_t at : found->second.chunks) memory->SystemHeapFree(at);
  }
  g_movies.erase(found);
}

extern "C" REX_FUNC(rex_sub_827206C0) {
  using namespace larecomp::swf_pool;
  const uint32_t path = ctx.r3.u32;
  char name[96] = {};
  if (path) std::snprintf(name, sizeof(name), "%s", reinterpret_cast<const char*>(base + path));
  __imp__rex_sub_827206C0(ctx, base);
  if (!ctx.r3.u32) return;
  std::lock_guard lock(g_mutex);
  g_files[ctx.r3.u32] = name;
}

#endif  // REXGLUE_HAS_XEO3_TARGET

// The names over the other players' cars in a room of more than 16.
//
// How the game does it (IDB): the HUD movie has 16 name clips. sub_8228DC90 goes over
// them every frame and gives clip i the player with number i: sub_8228BED8 writes the
// names that changed, sub_82289530 the place on screen, the team colour and how visible
// it is (nothing past a distance from the camera or behind it). Players 16 and up never
// had a name.
//
// Here, while there is such a player, the clips go to the 16 players closest to the
// camera. A player keeps its clip as long as it is one of them, so that names do not
// jump between clips. Without one, clip i is player i as in the game.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <utility>

#include "larecomp_guest.h"

REX_EXTERN(__imp__rex_sub_8228DC90);
REX_EXTERN(rex_sub_822A39C8);  // (player manager) -> this player

namespace {

constexpr int kClips = 16;
constexpr int kMaxPlayers = 31;
constexpr uint32_t kPlayerManager = 0x82874374u;  // +8 = the players by number, +132 = how many numbers
constexpr uint32_t kPlayers = 8, kPlayerCount = 132;
constexpr uint32_t kPlayerCar = 48, kPlayerGamer = 1220;
constexpr uint32_t kCarPosition = 144 + 48;
constexpr uint32_t kViews = 0x8287E064u, kView = 0x8288B9F0u;  // the view the names are placed with
constexpr uint32_t kViewPosition = 112;
constexpr float kStay = 0.8f;  // of its squared distance counts for a player that has a clip

// Read and written by the HUD's update only.
bool g_active = false;
std::array<int, kClips> g_player{};  // clip -> player, -1 none
int g_clip = 0;                      // the one being placed

uint32_t Rd32(uint32_t a) {
    uint32_t v;
    std::memcpy(&v, larecomp::guest::Membase() + a, 4);
    return __builtin_bswap32(v);
}
float RdF(uint32_t a) {
    const uint32_t v = Rd32(a);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}

void Assign() {
    g_active = false;
    const uint32_t manager = Rd32(kPlayerManager);
    if (!manager) return;
    const int count = std::min(int(Rd32(manager + kPlayerCount)), kMaxPlayers);
    bool past = false;
    for (int i = kClips; i < count; ++i) past |= Rd32(manager + kPlayers + 4u * uint32_t(i)) != 0;
    const uint32_t views = Rd32(kViews);
    const uint32_t view = past && views ? Rd32(views + 4 * (Rd32(kView) + 45)) : 0;
    if (!view) return;

    const uint32_t own = larecomp::guest::Call<uint32_t>(rex_sub_822A39C8, manager);
    std::array<std::pair<float, int>, kMaxPlayers> near;
    int found = 0;
    for (int i = 0; i < count; ++i) {
        const uint32_t player = Rd32(manager + kPlayers + 4u * uint32_t(i));
        if (!player || player == own || !Rd32(player + kPlayerGamer)) continue;
        const uint32_t car = Rd32(player + kPlayerCar);
        if (!car) continue;
        float distance = 0;
        for (uint32_t axis = 0; axis < 12; axis += 4) {
            const float d = RdF(car + kCarPosition + axis) - RdF(view + kViewPosition + axis);
            distance += d * d;
        }
        if (std::find(g_player.begin(), g_player.end(), i) != g_player.end()) distance *= kStay;
        near[size_t(found++)] = {distance, i};
    }
    std::sort(near.begin(), near.begin() + found);
    found = std::min(found, kClips);

    const auto chosen = [&](int player) {
        return std::any_of(near.begin(), near.begin() + found, [&](const auto& n) { return n.second == player; });
    };
    for (int& player : g_player)
        if (player >= 0 && !chosen(player)) player = -1;
    for (int n = 0; n < found; ++n) {
        const int player = near[size_t(n)].second;
        if (std::find(g_player.begin(), g_player.end(), player) != g_player.end()) continue;
        *std::find(g_player.begin(), g_player.end(), -1) = player;
    }
    g_active = true;
}

}  // namespace

extern "C" REX_FUNC(rex_sub_8228DC90) {
    const bool was_active = g_active;
    if (!was_active)
        for (int i = 0; i < kClips; ++i) g_player[size_t(i)] = i;
    Assign();
    __imp__rex_sub_8228DC90(ctx, base);
}

// 0x8228C0A0 (before clrlwi r11,r11,24) in sub_8228BED8: r29 = the clip, r11 = is there
// a player with that number.
void NameTags_8228C0A0(PPCRegister& r11, PPCRegister& r29) {
    if (g_active && r29.u32 < uint32_t(kClips)) r11.u64 = g_player[r29.u32] >= 0;
}

// After `mr r4,<clip>` where r4 is handed on as a player's number.
void NameTags_Player(PPCRegister& r4) {
    if (!g_active || r4.u32 >= uint32_t(kClips)) return;
    g_clip = r4.s32;
    r4.s64 = g_player[r4.u32];
}

// In sub_82289530 after `lwz r4,136(r30)`: the player's number, used as its clip.
void NameTags_Clip(PPCRegister& r4) {
    if (g_active) r4.s64 = g_clip;
}

#else
#include <rex/ppc/context.h>
void NameTags_8228C0A0(PPCRegister&, PPCRegister&) {}
void NameTags_Player(PPCRegister&) {}
void NameTags_Clip(PPCRegister&) {}
#endif

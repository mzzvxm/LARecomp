// Online session size limits. MCLA treats a session of more than 8 players as
// "big" and switches parts of the world off for it; this lifts those switches.
//
// Where the "MaxPlayers > 8" tests live (IDB):
//   sub_8226BAD0 (CreateGame) @0x8226BBE4  byte write to r27+0x2F4: netMgr+756 =
//       MaxPlayers > 8. Read by sub_82280430 (world props / traffic), sub_822A9D98
//       (damage deformation) and sub_822F0A38 (debris).
//   sub_8226BCF0 (JoinGame) @0x8226BDB4  byte write to r31+0x2F4: the same flag, from
//       the joined session's public plus private slots.
//   sub_82289F20 (session defaults), jumptable case 3 @0x8228A0F0: comparison of r11 with 8
//       on the MaxPlayers value; above 8 the default of that property becomes 0.
//   sub_826583C0 @0x82658650 and sub_82656A88 @0x82656B60 (the "create match"
//       menu, when it opens and when the MaxPlayers row changes): comparison of r11 with 8;
//       above 8 the Traffic row is greyed out.
// None of them touches the Change Vehicle row of the pause menu (that is
// sub_82661CC0 and depends on the net object's +0x10/+0x18, not on this).

#ifndef REXGLUE_HAS_XEO3_TARGET
#include "settings/larecomp_settings.h"
#include <rex/ppc/context.h>

// 0x8226BBE4, before the store: r11 is the "more than 8 players" flag.
void Hook_NetBigSessionFlag(PPCRegister& r11) {
    if (larecomp::settings::net_lift_big_session_limits.Get()) r11.u64 = 0;
}

// 0x8226BDB4, before the store: r8 is the same flag when joining a session.
void Hook_NetBigSessionJoinFlag(PPCRegister& r8) {
    if (larecomp::settings::net_lift_big_session_limits.Get()) r8.u64 = 0;
}

// 0x8228A0F0, before comparison of r11 with 8: r11 is the MaxPlayers value being compared.
void Hook_NetBigSessionDefault(PPCRegister& r11) {
    if (larecomp::settings::net_lift_big_session_limits.Get()) r11.u64 = 0;
}
// 0x82658650 and 0x82656B60, before comparison of r11 with 8: r11 is the MaxPlayers value that
// greys out the Traffic row of the "create match" menu.
void Hook_NetBigSessionTrafficRow(PPCRegister& r11) {
    if (larecomp::settings::net_lift_big_session_limits.Get()) r11.u64 = 0;
}
#else
// XEO3 stubs: empty implementations so the linker resolves codegen calls.
#include <rex/ppc/context.h>
void Hook_NetBigSessionFlag(PPCRegister&) {}
void Hook_NetBigSessionJoinFlag(PPCRegister&) {}
void Hook_NetBigSessionDefault(PPCRegister&) {}
void Hook_NetBigSessionTrafficRow(PPCRegister&) {}
#endif

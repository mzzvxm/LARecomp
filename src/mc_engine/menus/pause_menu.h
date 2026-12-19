#pragma once

#include <filesystem>
#include <rex/ppc/context.h>

void InitPauseMenuHooks();

// OnPreSetup, before any guest code: sets the SDK's `user_language` (the console language the
// game's own language mapper reads) from LARecomp's `language` cvar, so the string table, the
// hard-coded text, the achievements and Discord all follow it. `auto` and `pt` leave user_language
// alone (no XLanguage gives the Portuguese block). Not saved to larecomp.toml (NoteStartupCvar).
// A `language` value in larecomp.toml that is not offered at all is logged and taken as auto; a
// saved pt is kept, and takes effect only when the mods' string tables have Portuguese text.
void InitLanguageSetting();

// Pop one level off the VirtualHSM navigation stack -- the same call the B
// button makes. The cutscene gallery uses it to walk the pause menu off screen
// before it starts a scene, since the game stays paused while any of it is up.
bool PauseMenuPopStack();

// Writes `text` under `key` in the game's string table, adding the entry when the
// table has none, so a menu state can name it (desc="key"). Guest thread.
void PauseMenuSetGameString(const char* key, const char* text);

// True while the UI OPTIONS menu is the top form (the one the pad goes to).
bool PauseMenuUiOptionsOpen();

// The color buttons (mcla_menu::Color rows) of the RexGlue menu on top, for
// the swatches ui_palette.cpp draws beside them. Guest thread.
struct PauseMenuColorRows {
    static constexpr int kMax = 8;
    int count = 0;
    int row[kMax] = {};           // list row of each button
    const char* cvar[kMax] = {};  // its cvar
    int value[kMax] = {};         // 0 = the game's own color, 1.. = swatch
    int values = 0;               // how many values a button has
    int open = -1;                // the button whose strip is open, or -1
    int scroll = 0;               // first list row on screen
};
// False when the top form is not a RexGlue menu with color buttons.
bool PauseMenuColorButtons(PauseMenuColorRows* out);

// Close every RexGlue menu that is open, top first, the way B would. The
// cutscene gallery calls this when it unpauses the game to play a scene, so no
// menu of ours is left on the open-form stack holding the pad.
void PauseMenuLeaveSubmenu();
// Closes the pause menu the way its CONTINUE row does (the game's own PM_Continue, sub_8265F428: closes the pause form, goes
// back to the in-game state, clears the menu flag; our menus first, as PauseMenuLeaveSubmenu). Guest thread. The game is
// unpaused a few frames later, not on return. False, and nothing done, when the pause screen is not open (PM_Continue would move
// the machine out of a state it knows nothing about) or when the game's function is not there. The server browser's join uses it:
// a join must not drive the menu machine while the pause screen is up (online/server_browser/browser_join_core.h).
bool PauseMenuClose();
// The pause screen (mcPauseForm, form 71) is open. Not the game's paused flag: in an online session the pause menu is a local pause
// and the flag stays 0 with the screen up; and the flag is also set by the full map or a toolkit pause with no pause screen at all.
// Guest thread (it reads the form's open byte, which only the guest thread writes).
bool PauseMenuOpen();
// RESTART GAME (the QUIT form): post the save and restart to the UI thread.
void PauseMenuRestartGame();
// Window close and the restart task save pending settings here. A foreign caller
// waits up to 500 ms for keyboard state; on timeout keyboard lines are left as
// they were and unrelated settings are saved. The first timeout is logged.
void PauseMenuSavePendingSettings();
// Settings overlay save; false if the keyboard retry was refused, the lock
// wait expired, or the write failed. On timeout unrelated settings are saved.
bool PauseMenuSaveOverlay(const std::filesystem::path& path);

// Once per UI update (swf_dom.cpp), guest thread: closes our menus if the
// pause screen they were opened over goes away under them.
void PauseMenuFormsTick();

void Hook_CapturePMContinue(PPCRegister& r3);
bool Hook_EnablePMSave(PPCRegister& r3, PPCRegister& r4);
bool Hook_EnablePMTeste(PPCRegister& r3, PPCRegister& r4);
bool Hook_PMLodTrafficClick(PPCRegister& r3, PPCRegister& r31);
bool Hook_PopulateRedirect(PPCRegister& r3);

// What the game rendered last, for the mouse in the menus (input/menu_mouse.cpp): the ACTIVE mcListViewFixed Hook_ListViewPopulate saw last (one the renderer draws: the pause screen offers the
// lists of its other tabs to the hook too) and the UIMenu Hook_PopulateRedirect saw last
// (0 = none yet), each with a counter that says which of the two is the later (the larger number; 0 = never). Any thread; the objects are the guest's, read on the guest thread.
uint32_t PauseMenuLastList();
uint32_t PauseMenuLastListSeq();
uint32_t PauseMenuLastUiMenu();
uint32_t PauseMenuLastUiMenuSeq();
// The list of the menu of ours that is on top of the pause screen (a settings page: its form's list, exact where the last one rendered may be older), 0 when the top form is not one of ours.
uint32_t PauseMenuTopOurList();
// Whether `list` is the list of one of our pages (they are 432 stage pixels wide from x 136, the game's own pages 316 from x 218: the mouse's model of a page).
bool PauseMenuIsOurList(uint32_t list);
bool MCLA_MenuListNullTableGuard(PPCRegister& r30);

// Skip a vfunc call through a menu list whose vtable is null -- see the comment
// on the definition. Guards the crash that took the game down when the pause
// menu was reopened after a cutscene replay.
bool MCLA_PauseListVtableGuard(PPCRegister& r31);
bool Hook_RexGlueCancel(PPCRegister& r31);
bool Hook_FlashCommandLog(PPCRegister& r5);
bool Hook_ListViewPopulate(PPCRegister& r3);

// sub_82218A38 (string table SetLanguage, r4 = index into the .strtbl language
// table). The game's mapper already gives the index the `language` cvar asks for
// (InitLanguageSetting) for en/es/fr/de/it; this only logs and corrects it if the two ever
// differ. For pt it sets index 5, when the mods' string tables have Portuguese text (decided
// here, at the first call: the mod files are known by then).
bool Hook_StringTableLanguage(PPCRegister& r3, PPCRegister& r4);

// Options > Controller key dispatch (sub_8264D0D8). Handles accept/customise
// on the extra "PLAYSTATION BUTTONS" row that Hook_ListViewPopulate appends to
// that screen, so the game never applies a control preset for it.
bool Hook_ControllerMenuKey(PPCRegister& r3, PPCRegister& r4);
bool Hook_MenuKeyDispatch(PPCRegister& r31, PPCRegister& r28, PPCRegister& r27);

// SYSTEM LINK > ONLINE. The SYSTEM LINK window is FlashNavigator drawing the
// "LAN" UIMenu into the pop-up movie. Hook_LanFillElement (0x8222064C, inside
// sub_82220308) makes the ONLINE element a checkbox; Hook_LanAccept
// (0x8263B9F0, inside the UIMenu event handler sub_8263B9A0) takes A on it.
void Hook_LanFillElement(PPCRegister& r27, PPCRegister& r28, PPCRegister& r30);
bool Hook_LanAccept(PPCRegister& r30, PPCRegister& r28);
void Hook_CarbonGarageProbe(PPCRegister& r3);
void Hook_CarbonGarageSelect(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5,
                             PPCRegister& r6);
void Hook_CarbonUiTick(PPCRegister& r3);

// Called from the SCXML state-activate hook (0x8268DDD8) with the name of the
// state being entered. Selecting a garage menu item activates that item's
// state, which is the only click signal the garage screen gives us.
void CarbonOnStateActivate(const char* name, uint32_t state);

#pragma once
//
// The mouse in the game's menus: hover moves the highlight to the row under the pointer, a left click is the menu's ACCEPT on that row (on a settings row's
// `<` or `>` side, LEFT or RIGHT: it steps the value), the right button and the back button are BACK, the wheel moves the highlight up and down. The pointer is shown while a menu is
// up and the mouse is the device in use (input_state.h). One setting, `menu_mouse` (MOUSE IN MENUS, on by default, live).
//
// How (menu_mouse_core.h has the rules and says why): the game's menus take no mouse, so the rows are read from the movie's own layout (the clip that holds slot0..slotN, usually
// menu.slotsA: each slot's place is the world matrix the last draw left in the instance, put through the movie's scale onto the screen), the pointer is put on the same stage (the middle
// 16:9 block of the frame, the way the UI is drawn), and what the pointer does goes in through the game's own menu buttons (keyboard_native.h PressMenuKey), so a click is exactly A. The
// one direct call is the list's own "select row" slot for the hover.
//
// The pause movie is the exception to "put through the movie's scale": the game draws it on a card in a 3D scene, turned away a little, so its rows are placed by a measured projection from
// the slots' world y and the prompt bar's (menu_mouse_core.h "The pause card"). Every other movie is scaled onto the stage.
//
// Two kinds of menu can be read (the one the game rendered last is tried first, and is taken only if the clip tree shows the rows it has):
//   lists    the pause menu's pages and every settings page, some of the garage's pages (an mcListViewFixed: highlight, scroll and row count are read from the list, whose rows may be
//            row objects, a table or a vhsm state; the hover sets the highlight directly). The pause movie with no slot clips at all gets a model of its pages (the pictures' numbers);
//   UIMenus  the garage's main menu, the pop-ups and dialogs FlashNavigator draws into a movie's `menu` object (the highlighted row is read from the UIMenu; the hover walks the
//            highlight with UP / DOWN presses and gives the menu up when the presses do not move it).
// Anything else (a movie with no slot clips, a layout that is not a list of text rows, an object that does not look like a live list) is a FALLBACK menu: hover does nothing, a left
// click is ACCEPT on the highlighted row wherever the pointer is, except in the garage where it does nothing; the wheel and the right button work as always. The log says which menus were which and why (`[menu-mouse] menu ...`);
// the debug settings menu_mouse_dump / menu_mouse_dump_new log the candidates and the clip tree.
//
// A click takes the place of its own message (the window's message hook notes where each button-down message was; SDL's own place on the event can be the desktop cursor's: menu_mouse_core.h
// "Where a click was"). A movie other than the pause menu is a fallback menu unless the debug setting menu_mouse_trust_layouts is on: its layout is a clip-tree scale nobody has checked
// against a picture (menu_mouse_core.h LayoutTrusted).
//
// Not handled: the pause menu's tab strip (LB / RB on the keyboard), the full map (map_mouse.cpp has its own), the Sidekick phone, the title and the sign-in screens.

#include <cstdint>

#include <rex/ppc/context.h>

namespace larecomp {

// Once per UI update (swf_dom.cpp, right after the game's UI step), guest thread: takes the window's mouse events since the last tick and does what they mean.
void MenuMouseTick(uint8_t* base);

// The pointer belongs on screen: a menu is up, the mouse is the device in use, the window has the focus and the setting is on. cursor_hide.cpp keeps the pointer visible while it is
// true. Any thread.
bool MenuMouseWantsPointer();
// True only after a held mouse button has crossed the menu drag threshold.
bool MenuMouseDragging();
// True in the garage's car view, which has no menu movie.
bool MenuMouseGarageCamera();
// Focus used by menu camera captures; the test override is off by default.
bool MenuMouseCaptureFocus(bool focused);
// The same focus, device and screen gate used by the camera wheel handler.
bool MenuMousePhotoWheelOwns(const uint8_t* base);
// Published by the menu tick for the window-input thread.
bool MenuMousePhotoWheelOwned();
// Camera wheel zoom: +1 is zoom in, -1 is zoom out, 0 is idle.
int MenuMousePhotoZoom(const uint8_t* base);

}  // namespace larecomp

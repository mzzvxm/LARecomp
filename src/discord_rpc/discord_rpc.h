#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

enum class LarecompDiscordState : uint32_t {
  Boot = 0,
  Loading,
  MainMenu,
  Garage,
  FreeRoam,
  Race,
  Pause,
  Credits,
  Unknown,
};

void LARECOMP_Discord_Init();
void LARECOMP_Discord_Shutdown();
// Per frame, from the game's thread (RpcOnRaceTick): acts on a change of larecomp_discord_rpc made since the last call, which is live
// (rpc_toggle_rules.h). A flag read and nothing else while the setting has not changed.
void LARECOMP_Discord_Poll();

void LARECOMP_Discord_SetState(LarecompDiscordState state);
void LARECOMP_Discord_SetStateText(LarecompDiscordState state,
                                   std::string_view details,
                                   std::string_view state_text);

void LARECOMP_Discord_SetLoading();
void LARECOMP_Discord_SetMainMenu();
void LARECOMP_Discord_SetGarage();
void LARECOMP_Discord_SetFreeRoam();
void LARECOMP_Discord_SetRace();
void LARECOMP_Discord_SetPause();
void LARECOMP_Discord_SetCredits();

// -----------------------------------------------------------------------------
// i18n for Rich Presence text. Discord does NOT translate presence -- it shows
// the literal string to everyone -- so we localize here. Language follows the
// cvar larecomp_discord_rpc_language ("auto" = follow the game's user_language).
// Add a language by appending a column to the table in discord_rpc.cpp.
// -----------------------------------------------------------------------------
enum class RpcStr {
  DrivingFmt,        // "Dirigindo: %s"
  FreeRoamGeneric,   // details fallback in free roam
  FreeRoamState,     // state text, no district
  FreeRoamAreaFmt,   // state text with district, "%s"
  RacingFmt,         // "Em Corrida: %s"
  RaceStateGeneric,  // race state text, no district
  RaceAreaFmt,       // race state text with district, "%s"
  RaceGeneric,       // race details fallback
  CustomizingFmt,    // "Customizando: %s"
  InGarage,
  // Race subtypes
  RaceStreet, RaceMission, RaceSeries, RaceTournament, RaceWager, RaceTimeTrial,
  RaceDelivery, RacePayback, RaceRedLight, RaceFreeway, RaceBeatMeThere, RaceOnline,
  // Series / tournament standings (see RpcOnRaceTick)
  SeriesProgressFmt,      // wins so far / wins needed, "%d" "%d"
  SeriesRaceFmt,          // series race number when the target is unknown, "%d"
  TournamentProgressFmt,  // race n of m + points, "%d" "%d" "%d"
  // Per-state details (top line)
  DetBoot, DetLoading, DetMainMenu, DetGarage, DetFreeRoam, DetRace, DetPause, DetCredits, DetDefault,
  // Per-state text (bottom line)
  TxtBoot, TxtLoading, TxtMainMenu, TxtGarage, TxtFreeRoam, TxtRace, TxtPause, TxtCredits, TxtDefault,
  Count
};

// Localized string for the current RPC language.
const char* RpcTr(RpcStr key);

// Called (from the district hook) with the player's current district index.
// Updates the Rich Presence area live while in Free Roam / a Race. Cheap: it
// only rebuilds when the district actually changes.
void RpcOnDistrictChanged(int district_idx);

// Per-frame tick (Patch_DeltaTimePre). Re-reads the live race object so the
// presence can name the race being run and, in a series or tournament, how the
// player stands in it. Self-throttled; a no-op outside a race.
void RpcOnRaceTick();

// True while the game's own state machine is in its Cruising state (free roam, the last "Cruising" / "Racing" / "Garage" / "Loading" /
// "Intro" activation: a pause menu in free roam is still free roam). The traffic probe's spawn test asks it.
bool RpcInFreeRoam();

// The activity the same activations say (Boot until the first one): the server browser's join refuses to start from a race or the
// garage and waits for free roam in the others (online/server_browser/browser_join_core.h). A pause menu in free roam is FreeRoam.
LarecompDiscordState RpcActivity();

// The player's current car as the presence names it, empty when unknown. Guest thread.
void RpcVehicleName(char* out, size_t out_size);

#pragma once
//
// Live time of day. See time_of_day.cpp for the RE map.
//

// Current world hour (0-24), or -1 if the lighting manager is not up yet.
float TimeOfDay_GetHour();

// Ask for a specific hour for as long as the caller keeps asking — used by the
// menu-camera shots, so a saved shot can carry the lighting it was framed in.
// Pass a negative hour to stop asking. The request is honoured before the
// next fog update and outranks time_of_day_hold.
void TimeOfDay_RequestHour(float hour);

// The hour of a running scene (trailer toolkit, cinematic/scene_runtime.cpp). Its own channel, so nothing that clears a
// menu shot's request (menu_camera.cpp does it on every gameplay frame) can take a scene's with it. It outranks a menu
// shot's request, time_of_day_realtime and time_of_day_hold: while a scene sets an hour the world is at that hour, and
// when the scene lets go (negative hour) the hold, the clock or the day cycle carry on as before. The scene renews or
// releases it on every update.
void TimeOfDay_SceneHour(float hour);

// ── Weather ────────────────────────────────────────────────────────────
// Engine indices: 0 Nice, 1 Cloudy, 2 Stormy, 3 Foggy (name table 0x827E1B00).

// Current weather index, or -1 if the globals are not up yet.
int Weather_GetIndex();

// Live 4-weather blend weights from guest memory: [0]=nice, [1]=cloudy, [2]=stormy, [3]=foggy.
// Returns true when read from guest memory (falling back to one-hot Weather_GetIndex if needed).
bool Weather_GetWeights(float out_weights[4]);

// Same renew-or-lapse contract as TimeOfDay_RequestHour: a menu-camera shot can
// carry the sky it was framed under. Pass a negative index to stop asking.
void Weather_RequestIndex(int index);

// The sky of a running scene: the same own channel and priority as TimeOfDay_SceneHour, over the weather cvar (also
// 'real') and a menu shot's sky. Pass a negative index to let go.
void Weather_SceneIndex(int index);

// Lowercase name <-> index, for the shot file. Returns nullptr / -1 on a miss.
const char* Weather_IndexToName(int index);
int Weather_NameToIndex(const char* name);

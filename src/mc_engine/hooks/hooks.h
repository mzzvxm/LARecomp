#pragma once

void InitHooks();
void StopFreezeWatchdog();

#include <string_view>
#include <rex/ppc/context.h>
void SteeringFeedbackSave(PPCRegister& r31);
void SteeringFeedbackEncoded(PPCRegister& r31);
void SteeringFeedbackBegin(PPCRegister& r31, PPCRegister& r3);
void SteeringFeedbackRamp(PPCRegister& r31, PPCRegister& value);
void KeyboardSteerApproach(PPCRegister& f2);
void KeyboardSteerRise(PPCRegister& f13);
void KeyboardSteerFall(PPCRegister& f13);
void ApplyEnvViewHold(PPCRegister& effective, const PPCRegister& renderer);
void FinishEnvViewPhase(const PPCRegister& phase);
bool Patch_SkipHeldEnvironmentPhase(PPCRegister& phase);
void BeginHudMapPass(PPCRegister& movie);
void SampleHudMapTransform(const PPCRegister& stack, PPCRegister& zoom);
void ResolveHudMapPass();
void EndHudMapPass();

bool Patch_AspectRatio_82233EB4(PPCRegister& f0, PPCRegister& f30);
bool Patch_AspectRatio_82214BB8(PPCRegister& f10);
bool Patch_AspectRatio_822E5E68(PPCRegister& f12, PPCRegister& f30);
bool Patch_AspectRatio_8223E5E0(PPCRegister& f13);

// Ultrawide markers (mc_engine/display/ultrawide.h). The floating gamertag's Flash x, after
// float product in f7 in sub_82289530; the two ends of the queued world icons' draw, sub_82236558.
void Patch_UiMarkerX_82289808(PPCRegister& f7);
void Patch_UiMarkerY_82289810(PPCRegister& f8);
void Patch_UiWorldIcons_Begin();
void Patch_UiWorldIcons_End();

// The Flash player's draw of one instance, sub_825FB348: its entry (r3) and its exit at 0x825FB698 (r30). Tells the
// renderer which draws are one HUD corner piece (ultrawide.h, hud_width).
void Patch_UiPiece_Begin(PPCRegister& r3);
void Patch_UiPiece_End(PPCRegister& r30);
void Patch_CardCameraFov_82725E2C(PPCRegister& f1, PPCRegister& f2);
void Patch_CardCameraFov_82725F28(PPCRegister& f1, PPCRegister& f2);

// The nav map's visible ground (sub_826206B0), the load of its 16:9 constant at 0x82620700.
bool Patch_MapVisibleAspect_82620700(PPCRegister& f27);
// ... and its half vertical field of view, the load at 0x82620708 (after it).
void Patch_MapVisibleHalfFov_82620708(PPCRegister& f31);

// The orthographic debug camera's width (sub_822C0320), the load of 1.77778 at 0x822C0918.
bool Patch_AspectRatio_822C0918(PPCRegister& f0);

// The cutscene camera's vertical field of view (sub_822C0320): f1 is the divisor of float division in f12 at 0x822C04E8.
void Patch_CutsceneFovAspect_822C04E8(PPCRegister& f1);

bool Patch_DisableDoF();
void Patch_DofComposite(PPCRegister& r3);

void Patch_ScaleTrafficLOD(PPCRegister& f0);

// Removes ride height from the wheel-fit validator sub_82392F68 so the shop can
// reach the full stock table (rh+300 .. rh_800, i.e. +3 .. -8). See vehicle.cpp.
void Patch_RideHeightFit(PPCRegister& f30);

// Skips the whole sub_82392F68 fit test, unlocking every stock rim size, tire
// profile, tire width and ride height. Supersedes Patch_RideHeightFit.
bool Patch_WheelFitBypass();
void UpdateCityLODMemory();

void Patch_CameraStateClass(PPCRegister& r31);
void Patch_FOVScale(PPCRegister& f1, PPCRegister& r24);
void Patch_PauseShotFov(PPCRegister& f31, PPCRegister& r29);

void Patch_DeltaTimePre();
bool MCLASceneSuppressPoliceSpawn();
void LogScenePolice();
void Patch_DeltaTime(PPCRegister& r24);
void Patch_SingleTile(PPCRegister& r7, PPCRegister& r8, PPCRegister& r17, PPCRegister& r25, PPCRegister& r28);
bool Patch_EdramLimit(PPCRegister& r3, PPCRegister& r30, PPCRegister& r11);
bool Patch_FenceSpinThrottle();
bool Patch_DebugCamGate();
void Patch_DebugCam(PPCRegister& r3);

void Patch_BypassVehicleDLC(PPCRegister& r30);
void Patch_DevOptionRegistered(PPCRegister& r3);
bool Patch_ImpostorShadowGuard(PPCRegister& r3);

// NOTE: the online hooks (tournament, System Link content gate, Xbox LIVE) moved
// out of hooks.cpp into src/mc_engine/online/. The recompiler declares each
// midasm hook itself, so they need no declaration here.

// Forwards the player's current district index (r3 = return of mc::LookupDistrict
// via Racer_GetCurrentDistrict, hooked after the bl at 0x822ADEE0) to the Discord
// RPC, which updates the presence live while driving. Fires on the game's own
// district queries, so no separate tick is needed.
void Hook_CaptureDistrict(PPCRegister& r3);

bool Patch_SpeedUnits(PPCRegister& r11);
void Patch_SpeedLimitUnits(PPCRegister& r8);

// Button prompt glyphs (button_prompts cvar). The UI movies carry both the 360
// and the PS3 art and choose with the mcRegistry int "platform"; these own that
// flag. Hook_PlatformVarInit captures the registry entry as mcUIManager builds
// it, Patch_PlatformPush feeds the per-movie push in sub_821F8038, and
// TickButtonPrompts (called from Patch_DeltaTimePre) applies live cvar changes.
// With prompts_live (the default) the flag stays 0 (Xbox) and keyboard_native.cpp paints
// the glyph family in use into the Xbox bitmaps, which reaches screens already open.
void TickButtonPrompts();
// The glyph set in use is the PlayStation one: button_prompts = playstation, or auto while a Sony controller was used last (input_state.h).
bool ButtonPromptsArePlayStation();
void Hook_PlatformVarInit(PPCRegister& r27);
bool Patch_PlatformPush(PPCRegister& r5);
// AVM action-buffer entry (sub_825EE970, r3 = swf context). Pushes
// _global.platform into each live movie so the glyph set can change without a
// reboot — the movies only read the registry value on their own frame 1.
void Hook_SwfContextEnter(PPCRegister& r3);

// LZX streaming decompression probe (lzx_stats cvar): brackets the
// XMemDecompressStream call inside zlibInflater::InflateBegin (sub_821D5E10).
void Hook_LzxDecompressPre(const PPCRegister& r1);
void Hook_LzxDecompressPost(const PPCRegister& r1, PPCRegister& r3);

// Vinyl importer/exporter: cache the current car's vinyl regen args at the
// sub_8236D850 entry (r3=work-area, r4=paint, r5=tex, r6=player index) so the
// export/import can reach the layer block and replay a regen.
void Hook_CacheVinylPaint(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5, PPCRegister& r6);
void Hook_PhotoModeCapture(PPCRegister& r3);

// BadassBaboon's Recomp Adjustments: Continuous-time exponential camera smoothing, suspension damping & vehicle physics filters
void MCLACameraPosSmoothing(PPCRegister& f13);
void MCLACameraLookAtSmoothing(PPCRegister& f0);
void MCLACameraBoomFilters(PPCRegister& f13, PPCRegister& f9, PPCRegister& f1);
void MCLACameraShakeFilter(PPCRegister& f31, PPCRegister& f30, PPCRegister& f29, PPCRegister& f0, const PPCRegister& r1,
                           PPCVRegister& v126);
void MCLACameraTransitionSmoothing(PPCRegister& r27, PPCRegister& r26, PPCRegister& r4, const PPCRegister& r1);
void MCLACameraTransitionComplete(PPCRegister& r3);
// Vinyl Editor layer movement (sub_8269D198) and paint colour picker steps scaled to real frame time:
// see livery_input.h / livery_input.cpp.
void MCLALiveryLayerStep(PPCRegister& f13, PPCRegister& r31, PPCRegister& r30,
                         PPCRegister& r26, PPCRegister& r28, PPCRegister& r27,
                         PPCRegister& r9);
void MCLALiveryLayerRotate(PPCRegister& f31, PPCRegister& r31);
void MCLAChassisDepthSmoothing(PPCRegister& f0);
void MCLAChassisGroundPushbackDamper(PPCRegister& f0, PPCRegister& f3);
void MCLAChassisPushbackAccel(PPCRegister& f1);
// mcBikeGyro::Update (sub_823688B8) smoothed position / velocity lerp factors.
void MCLABikeGyroPositionFilter(PPCRegister& f13);
void MCLABikeGyroVelocityFilter(PPCRegister& f0);
void MCLATireSlipSmoothing(PPCRegister& f0);
// Ambient density. Fires after the density_tuning.xml parse (hooking the
// constructor is pointless -- the parse overwrites it), once per ambient zone;
// r31 is the zone, whose base IS the mcAmbientDensityTuning.
void MCLAAmbientDensityTuning(PPCRegister& r3);

// Traffic (va_) vehicles used as player cars: the chassis-bound substitution. See
// vehicle.cpp for the full story; the register pairs are (root-carrying reg, child reg).
void MCLA_TrafficChassisBound_8232D048(PPCRegister& r9, PPCRegister& r11);
void MCLA_TrafficChassisBound_8232D900(PPCRegister& r3, PPCRegister& r11);
void MCLA_TrafficChassisBound_8232E274(PPCRegister& r3, PPCRegister& r31);
// Diagnostic (tune_field_probe cvar): logs every tune field as it registers.
void MCLA_TuneFieldProbe(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5, PPCRegister& r6);

// One instruction after pgStreamer::Open returns inside sub_821E2940: r1+0x60
// is the resolved path and r3 the handle, -1 when the file was not found.
void MCLA_StreamOpenResult(const PPCRegister& r1, PPCRegister& r3);

// The streaming queue (stream_queue.cpp): requests set aside while the heap has no room for them, and the name of
// each file the streamer opened, for the log.
void Hook_StreamAllocated(PPCRegister& owner, PPCRegister& table, PPCRegister& result);
bool Hook_StreamPublish(PPCRegister& scheduler);
bool Hook_StreamTakePressure(PPCRegister& scheduler, PPCRegister& value, PPCRegister& city);
void Hook_StreamPriority(PPCRegister& scheduler, PPCRegister& request, PPCRegister& raw);
void Hook_StreamLastCandidate(PPCRegister& index);
void InitStreamQueue();
void TickStreamQueue();
void Hook_StreamForget(PPCRegister& scheduler, PPCRegister& request);
void Hook_StreamReopen(PPCRegister& request);
bool Hook_StreamPassOver(PPCRegister& scheduler, PPCRegister& request);
void Hook_StreamLowestWaiting(PPCRegister& scheduler, PPCRegister& lowest);
void StreamQueueNoteFile(uint32_t handle, std::string_view path);

// RAGE's fatal error (sub_821BD618), which spins forever and prints nothing.
// r3 is the format, r4 the first argument.
void MCLA_RageFatal(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5, PPCRegister& r6);

// One instruction after fiDevice's plain-file open returns inside
// sub_821CA6A8: r1+0x50 is the path and r3 the stream, zero when nothing
// opened. Covers the tunes, cameras and garage files the streamer never sees.
void MCLA_FileOpenResult(const PPCRegister& r1, PPCRegister& r3);

// First instruction of sub_82130678, the disc error handler: with `return` in the manifest hook the
// function body is skipped (there is no disc to be removed).
void MCLA_DiscErrorBypass();

// Driver animations of a car the game does not ship. Each hook sits one
// instruction after the sprintf that names them and hands the buffer to
// mc::modloader::AliasDriverAnimName, which swaps the new car's name for the
// one whose animations it borrows:
//   sub_823D2AB0 pack path    "$/resources/animation/Drv/%s/%s/%s", r1+0x80, 128
//   sub_823B7BD0 dictionary   "$/anim/Drv/%s/%s", r29, r28 bytes
//   sub_823B7E20 anim name    "%s_%s" / "%s_f%s", r1+0x50, 128
void MCLA_DriverAnimPack(const PPCRegister& r1);
void MCLA_DriverAnimDict(PPCRegister& r28, PPCRegister& r29);
void MCLA_DriverAnimName(const PPCRegister& r1);

// Entry of zlibInflater's decode step; r4 is its context. Says how much the
// decoder ate and produced, which is the only evidence a repacked resource that
// never arrives leaves behind.
void MCLA_InflateStep(PPCRegister& r3, PPCRegister& r4);
void MCLA_StreamBufferProbe(PPCRegister& r3);
void MCLA_DiscRetry();
void MCLA_DiscRetryOffset();
void MCLA_XmlHeaderRead(PPCRegister& r3);
void MCLA_AudioScriptOpen(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5);
void MCLA_AudioVoiceOpen(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5);
bool MCLA_AudioXmlResult(PPCRegister& r3, PPCRegister& r31);
bool MCLA_AudioVoiceResult(PPCRegister& r3, PPCRegister& r18);
void MCLA_PoliceAssetListOpen(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5, PPCRegister& r23);
bool MCLA_PoliceAssetListResult(PPCRegister& r3, PPCRegister& r26);
void MCLA_AudioScriptParsed(const PPCRegister& r1);
void MCLA_StartInputProbe();

// datResource's fixup error. r3 is the resource descriptor, r4 the message and
// r5 the address that fit no segment. Dumps the segment table, which names the
// resource by its sizes.
void MCLA_ResourceFixupError(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5);

// Inside the resource segment allocator, after the table has been built: r31 is
// the table -- the blocks a resource is actually broken into in memory.
void MCLA_ResourceSegments(PPCRegister& r31);

// Entry guard for phBoundComposite::ReleaseChildren; true skips the whole loop.
bool MCLA_TrafficBoundRelease_8259AA40(PPCRegister& r30);

// BadassBaboon's Recomp Adjustments: Foliage imposter shadows
bool Patch_DisableImposterShadows(PPCRegister& r11);

// BadassBaboon's Recomp Adjustments: Core 60 FPS clock delta pipeline
// The same timer's first instruction (0x821BDA90): a frame starts, for the GPU vendor's latency
// reducer (hooks/frame_timing.cpp, gpu/latency.h).
void MCLAFrameStart();
void MCLAFrameDelta(PPCRegister& r8);
void MCLA_GuestInterruptProbe(PPCRegister& r3, PPCRegister& r31);
// The two fixed-timestep substitution paths in sub_821BDA90. MCLAUseRealDelta
// jumps over loc_821BDB58 (0x821BDB58 -> loc_821BDC34) when real_frame_delta is on;
// MCLAFixedStepPath rewrites f11 on the loc_821BDB90 path, which that jump does
// not cover.
bool MCLAUseRealDelta();
void MCLAFixedStepPath(PPCRegister& r3, PPCRegister& f11);

// Clocks kept true over a long session and at a high frame rate (hooks/timer_precision.cpp):
// the engine timer's two float clocks and the audio engine's clock keep an exact double sum, and
// the race / time trial / capture-the-flag millisecond clock carries the fraction of a
// millisecond from frame to frame instead of dropping it.
void MCLATimeAccumTotal(PPCRegister& r3, PPCRegister& f0);
void MCLATimeAccumGame(PPCRegister& r3, PPCRegister& f0);
void MCLAAudioClockAccum(PPCRegister& r9, PPCRegister& r29, PPCRegister& f0);
void MCLAGameClockCarry(PPCRegister& r11, PPCRegister& f0);

// A running scene's time scale (cinematic/scene_runtime.cpp): after the instruction at 0x821BDAB4 in sub_821BDA90, f13 is the scale
// float read from r3+84 into f13 loaded; the hook replaces it while a scene's time scale is on and leaves it alone otherwise.
void MCLATimeScaleOverride(PPCRegister& f13);

// A scene ambient car's paint (cinematic/cars.cpp, scene_seed.h): before the instruction at 0x826DF2DC in sub_826DF260, r3 is the number the game drew for the car's own generator and
// r31 the spawn queue's entry; the hook replaces r3 with the paint's seed for the entry of one of the scene's layout items and leaves it alone otherwise.
void MCLAAmbientCarSeed(PPCRegister& r3, PPCRegister& r31);

// Logs the audio dropout counter's closing line, once (hooks/audio_mixer.cpp). Safe from any
// thread; logs nothing if the game closed before the counter started.
void LogAudioDropoutSummary();

// The window gained or lost the focus (hooks/vibration.cpp). UI thread.
void VibrationFocus(bool focused);
// The game is closing: motors off. Before the Xbox triggers are let go, which pass the motors' level along.
void StopVibration();

inline double fpsCount;
inline bool showfps;

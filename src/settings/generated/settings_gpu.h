#pragma once
// LARecomp settings declared through REX_SETTING.
// All setting owners share the scope "larecomp". Members retain
// the names players know, so `larecomp.<name>` is the full name and `<name>` stays an alias (RegisterAll).

#include <string>

#include <rex/setting.h>
#include <rex/types.h>
#include "settings/immortal.h"

namespace larecomp::settings {

class GPUSettings final : public rex::SettingOwner {
 public:
  GPUSettings() : SettingOwner("larecomp") {}

  REX_SETTING(bool, build_shader_packs, false, "Builds the shader packs from your game files and closes, without starting the game: no "
    "window, no graphics. The launcher runs this at the end of its setup so that the first start "
    "has nothing to build. Progress is printed to the console; the log is logs/shader_build.txt. "
    "Exit code 0 when the packs are in place.", rex::kRequiresRestart, rex::kDebugOnly);

  REX_SETTING(bool, build_shader_packs_force, false, "With build_shader_packs: build even when the packs in place are current.", rex::kRequiresRestart, rex::kDebugOnly);

  REX_SETTING(bool, build_city_pack, false, "Builds the city pack (the city's geometry, for ray traced shadows) from your game files and closes, without starting the game: no "
    "window, no graphics. The launcher runs this in its setup on a PC whose graphics card can ray trace, so that ray traced shadows are ready at the first start; "
    "the game builds it itself in the background when it is missing and ray traced shadows are on. Progress is printed to the console; the log is "
    "logs/city_pack_build.txt. Exit code 0 when the pack is in place.", rex::kRequiresRestart, rex::kDebugOnly);

  REX_SETTING(bool, build_city_pack_force, false, "With build_city_pack: build even when the pack in place is current.", rex::kRequiresRestart, rex::kDebugOnly);

  REX_SETTING(bool, build_city_hit, false, "Builds the city hit data (the hit file and the texture file beside the city pack: the city's surfaces and pictures, for the ray traced effects "
    "that read them) from your game files and closes, without starting the game: no window, no graphics. It needs the city pack (build_city_pack first, or both on one command "
    "line). The launcher runs this in its setup on a PC whose graphics card can ray trace, so that those effects are ready at the first start; the game builds it itself in the "
    "background when it is missing and an effect that reads it is on. Progress is printed to the console like build_city_pack's; the log is logs/city_hit_build.txt. "
    "Exit code 0 when the hit data is in place.", rex::kRequiresRestart, rex::kDebugOnly);

  REX_SETTING(bool, build_city_hit_force, false, "With build_city_hit: build even when the hit data in place is current.", rex::kRequiresRestart, rex::kDebugOnly);

  REX_SETTING(bool, check_city_hit, false, "Checks the city hit data and closes, without starting the game: is it in place and current for your game files and the city pack beside it? "
    "Stat only (a moment): exit code 0 and the result 'up to date', or 1 and 'not current' with the reason. With build_city_hit, the check runs after the build. Progress "
    "is printed to the console like build_city_pack's; the log is logs/city_hit_check.txt.", rex::kRequiresRestart, rex::kDebugOnly);

  REX_SETTING(bool, check_city_hit_deep, false, "With check_city_hit: read the files back whole instead of checking the stamp (seconds, not a moment): the city pack, the hit file against "
    "it, and every picture of the texture file. Exit code 0 when all are whole, 1 with the counts of the problems when not.", rex::kRequiresRestart, rex::kDebugOnly);

  REX_SETTING(std::string, mcla_compare_effect, "bounce", "Developer tool (builds with LARECOMP_DEV_TOOLS only): which graphics effect the compare key flips off and on, to see "
    "what it does: bounce (the bounce light, the default), shafts (sun shafts), occlusion "
    "(ambient occlusion), filter (the sun shadow filter), selfrefl (the car's reflection of its own body) or bloom (the glow "
    "size fix: the select key does not walk to it, set it here or on the command line). The select key is F12 and the "
    "compare key F1 until they are rebound in the key bindings of F4 (bind_mcla_compare_next, bind_mcla_compare). F12 "
    "selects the next effect and shows which one in a label at the top of the screen; F1 shows the selected effect the other "
    "way than your setting has it, the label says how, and the next press puts your setting back. The flip is never "
    "saved, and it is dropped when the setting it flips is changed or this one is. Live.", rex::kDebugOnly, rex::Allowed("bounce", "shafts", "occlusion", "filter", "selfrefl", "bloom"));  // was inside a #if in the .cpp: check

  REX_SETTING(f64, mcla_compare_label_seconds, 1.5, "Diagnostic: how long the compare key's label stays up before it fades out (about 0.35 s more), 0.5 to 30. "
    "A test run takes its pictures a second after the press and sets it higher. Live.", rex::kDebugOnly, rex::Range{0.5, 30.0});  // was inside a #if in the .cpp: check

  // One alpha-to-mask pattern for every draw. MCLA draws its alpha-tested
  // surfaces twice over the same depth: the depth pre-pass (the ShadowBlend
  // shaders, whose colour becomes the shadow collector) with the solid offsets
  // 2, 2, 2, 2, then, after a colour clear, the colour pass under GREATER_EQUAL
  // with the dithered 3, 1, 0, 2. In two pixels of each quad the dithered
  // threshold is above the solid one (by 1/(2N) and 1/(4N) at N samples), so a
  // sample whose alpha lies between them keeps the pre-pass's depth -- what is
  // behind it fails the depth test -- and gets no colour: it keeps the clear,
  // 2.38 in the HDR target, a white dot. That is what the hardware rule the
  // shaders follow gives (Xenia's; Xenia shows the same dots): half a pixel at
  // the console's 2x, the whole pixel at 1x (mcla_gpu_msaa off); dots on fences
  // and foliage, a checkerboard on LOD cross-fades. Every draw on one pattern
  // makes a surface's depth and colour cover the same samples at any sample
  // count. With MSAA it is the dithered one the game gives its colour passes.
  // At 1 sample (mcla_gpu_msaa off, every upscaler) a dither has one sample per
  // pixel to spread over: a fixed 2x2 screen door on grass and fences that no
  // upscaler takes out (it does not move with the jitter). There every draw
  // takes the solid 2, 2, 2, 2 of the game's pre-passes, a plain threshold.
  REX_SETTING(bool, mcla_gpu_a2c_dither_all, true, "Alpha to coverage: every draw takes the same offsets, so a depth pre-pass the game draws "
    "with the solid ones (2, 2, 2, 2) covers the samples its colour pass (dithered 3, 1, 0, 2) "
    "covers: the dithered with MSAA, the solid at 1 sample (a dither there is a fixed screen "
    "door on grass and fences). Off: each draw keeps the game's offsets, as the "
    "console and Xenia -- samples the pre-pass gave depth and the colour pass dropped keep the "
    "clear (white dots on fences and foliage, a white checkerboard on LOD cross-fades; with "
    "MSAA off, whole pixels). Hot reload.", rex::kDebugOnly);

  REX_SETTING(std::string, mcla_gpu_aa, "off", "Anti-aliasing of the composed scene, before the UI: off, fxaa (FXAA 3.11, Xenia's "
    "preset) or smaa (SMAA 1x, preset HIGH). The image the game resolves into the front buffer includes it (photos "
    "too). Live.");

  REX_SETTING(bool, mcla_gpu_ab_interleave, false, "Diagnostic (render thread comparison): alternate the render thread's code under "
    "test between its old (A) and candidate (B) path every statistics window, and log each window's prepare time "
    "under its variant. Off: the candidate path always runs.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(std::string, mcla_gpu_adapter, "", "Adapter name to create the device on. Empty: on D3D12 the adapter Windows' "
                      "graphics setting for this app names, else the high-performance GPU; on "
                      "Vulkan Plume picks, or the GPU graphics_backend auto chose Vulkan for. The "
                      "emulated GPU (RENDERER: XENIA) runs on the same one unless d3d12_adapter or "
                      "vulkan_device is set.", rex::kRequiresRestart);

  REX_SETTING(std::string, mcla_gpu_anisotropy, "game", "Sharpens surface textures viewed at an angle. "
    "Choose game (original filtering), off, 2, 4, 8 or 16. Changes apply immediately.");

  REX_SETTING(std::string, mcla_gpu_ao, "auto", "Ambient occlusion: darkens creases, kerbs and where objects meet. On uses screen-space occlusion. "
    "Ray Traced uses geometry and falls back to screen space where rays are unavailable. "
    "Existing high and ultra settings select On. Also drawn behind the pause menu and on the map. Live.", rex::Allowed("auto", "off", "on", "rt", "high", "ultra"));

  REX_SETTING(bool, mcla_gpu_ao_cheap, true, "Diagnostic: use the combined screen-space AO filter. Off uses the original passes. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_ao_rotating_grid, false, "Diagnostic: the half-size ambient occlusion takes another of its four depth samples each frame (with no other effect reading the depth chain). Off keeps the centred sample, which does not flicker on thin cutouts. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_ao_bitmask, true, "Diagnostic: use finite-thickness visibility sectors for screen-space ambient occlusion. Off uses the horizon search. Live.", rex::kDebugOnly);

  REX_SETTING(f64, mcla_gpu_ao_car_reach, 0.4, "Diagnostic: how far what a car blocks of the sky light reaches on the road and the other things "
    "round it, as a share of the occlusion's radius (0.4 of the default 3 m is 1.2 m: the dark line "
    "where the tyres meet the road and the car's footprint, not a halo). The car's own body is "
    "darkened with the whole radius as before. 1 (or 0): a car blocks the sky light as far as a wall "
    "does. Live.", rex::kDebugOnly, rex::Range{0.0, 1.0});

  REX_SETTING(i32, mcla_gpu_ao_census, 0, "Diagnostic: every Nth guest frame (and the first three frames with the main view), one block "
    "of log lines with the main view's draws around the game's mid-scene depth resolve, that "
    "resolve (where it is, how big, inside EndTiling or not), the light constants the occlusion "
    "uses (PS c26 ambient, PS c39 sun colour, VS c16 sun direction), the depth clear value, the "
    "lens the game's motion blur draw gives, what the history did and a statistic of the linear "
    "depth (read back from the graphics card, so the first three frames and every Nth one run the "
    "depth passes even with the occlusion off). Frames where the main view does not have exactly "
    "one qualifying resolve are logged as they come (the first 40). 0: off. Live.", rex::kDebugOnly, rex::Range{0, 100000});

  REX_SETTING(f64, mcla_gpu_ao_fade_end, 160.0, "The distance, in the game's world units (about metres), where ambient occlusion has faded "
    "out entirely; it starts to fade at half of it. Fog, rain and particles are not darkened "
    "either way: they are drawn over the picture afterwards. Live.", rex::kDebugOnly, rex::Range{20.0, 1000.0});

  REX_SETTING(bool, mcla_gpu_ao_fast_math, true, "Diagnostic: the occlusion's and bounce light's sectors take the angle of each sample's horizon from a polynomial (Abramowitz and "
    "Stegun's, 6.8e-5 radians at the most, 0.0014 of one of the 32 sectors) in place of the hardware's acos, which "
    "costs less; every other saving of the occlusion's and the bounce light's shader passes is the same maths to a "
    "rounding error and has no switch. False: the hardware's acos (the shader as it was in that one respect), for "
    "comparing the cost and the picture. Live; the first frame after the change makes the other pipeline on the "
    "render thread (a debug switch: a hitch of tens of milliseconds, once).", rex::kDebugOnly);

  REX_SETTING(f64, mcla_gpu_ao_gbuffer_agree, 0.85, "Diagnostic (G-buffer normals): how close the G-buffer's surface normal must be to the one the depth gives before the ambient occlusion, the contact shadows and the bounce light keep it, as the cosine of the angle between them: 0.85 is 31.8 degrees, 1 keeps only a normal that is the depth's, -1 keeps every normal the G-buffer has (the choice as it was before the check, which shows the glass of a shop front and of a car black in the pause menu and the photo mode). It applies where the frame takes the G-buffer's normal: always in the pause menu, the photo mode and the garage; in the game view the contact shadows and the final light apply while contact shadows are on, and the occlusion and bounce light while mcla_gpu_ao_gbuffer_normals is on. Live.", rex::kDebugOnly, rex::Range{-1.0, 1.0});

  REX_SETTING(bool, mcla_gpu_ao_gbuffer_normals, false, "Diagnostic (G-buffer normals, off by default): in the game view the ambient occlusion and the bounce light take each pixel's surface normal from the G-buffer (the "
    "world normal of the surfaces whose shader has the G-buffer variant, turned into view space) in place of working it out from the depth's neighbours in "
    "every pass: no depth edge bends it, the passes read one image that a normal pass makes once a frame, and the bounce light's facing test reads the "
    "sample's normal instead of a second depth. A pixel the G-buffer holds no data for (impostors, billboards, the shaders no family covers yet) takes the "
    "depth's normal as before, and so does a frame without the plane (the map, a cutscene). While the contact shadows are on, they and the final "
    "light apply take these normals whatever this says. The pause menu, photo mode and garage always take them. False: the "
    "occlusion's and bounce light's passes work out the normal from the depth in the game view. Live; the first frame after the change makes "
    "the normal pass's pipeline in the background.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_ao_half_above_1080, true, "Diagnostic: above 1080 lines of render height (1440p, 4K, an upscaler's larger render size) the ambient "
    "occlusion's passes (depth chain, visibility, blur, history) run at half the picture's size, 720 lines for 1440p "
    "and 1080 for 4K, and the apply pass's depth-aware upsample puts the result back; 1080 lines and below are as "
    "they were. The occlusion's own 18 samples a pixel make a signal that has no more detail than that, so the picture "
    "is the same to within a thin edge and the passes cost a quarter. The contact shadows keep the picture's size "
    "(their own depth and images). False: every size at the size the quality says (the render size on ultra). With "
    "the bounce light on, mcla_gpu_ssgi_half decides instead (the bounce light's images give the visibility too). "
    "Live; the first frame after the change makes the images again.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_ao_uncovered_road, true, "Diagnostic: where a moving car has just been, the ambient occlusion does not keep the darkness "
    "the car cast on the road, which showed as a trail behind it. false: as it was. Live.", rex::kDebugOnly);
  REX_SETTING(i32, mcla_gpu_ao_history, 12, "Diagnostic: how many frames ambient occlusion averages to take its sampling noise out, 1 to "
    "64. Each frame's occlusion is found again in the next by the camera's motion and kept only "
    "where it is the same surface; more frames is smoother and slower to follow a moving shadow "
    "(a car's), fewer is noisier. 1: no averaging (two blur passes on every frame instead). Live.", rex::kDebugOnly, rex::Range{1, 64});

  REX_SETTING(std::string, mcla_gpu_ao_intensity, "default", "How strong ambient occlusion looks: light, default, strong or max. Each is a set of four "
    "numbers: how strongly it darkens, how far it looks for things that block the sky light, how "
    "hard the measure is pushed, and how much it also darkens the part of a surface the sun lights; "
    "the stronger ones reach farther and make every crease, corner and under-car shadow darker. "
    "Only used while mcla_gpu_ao is not off (the pause menu's AO INTENSITY row). Live.", rex::Allowed("light", "default", "strong", "max"));

  REX_SETTING(f64, mcla_gpu_ao_paint, 0.3125, "Diagnostic: how much of ambient occlusion a car's glossy paint takes. The colour of dark paint is nearly all the "
    "reflection of the sky, and a reflection is blocked only where the mirror ray is, not by the share of the sky a part "
    "cannot see, so a part that is partly covered (the uprights of a wing and the lid under it) lost most of its colour. On "
    "a car's pixels the occlusion's value (the image's, already raised to the look's power) is raised to this power: 1 "
    "darkens the paint like the world, smaller keeps more of its colour. The default, 0.3125, takes the default look's power "
    "(3.6) out again, so the paint is darkened by the share of the sky a part can see. Rounded to sixteenths, 1/16 to 1. "
    "Live.", rex::kDebugOnly, rex::Range{0.0625, 1.0});

  REX_SETTING(std::string, mcla_gpu_ao_rt, "off", "Ray traces short occlusion and sun shadows around cars. Off, ao, contact or both. Needs ray queries; occlusion also needs ambient occlusion. Live.", rex::Allowed("auto", "off", "ao", "contact", "both"));

  REX_SETTING(f64, mcla_gpu_ao_rt_length, 0.6, "Diagnostic: how far the ray traced occlusion's rays reach, in the game's world units (about metres): what your car blocks within it darkens "
    "the pixel, less the farther it is, nothing at the reach. A longer reach darkens more of the road round the car. Live.", rex::kDebugOnly, rex::Range{0.2, 2.0});

  REX_SETTING(i32, mcla_gpu_ao_rt_rays, 0, "Diagnostic: the ray traced occlusion's rays a pixel, 1 to 4; 0 (the default) is the occlusion's level (high 2, ultra 4). The occlusion's own "
    "history averages the frames, so a few rays a frame are enough. Live.", rex::kDebugOnly, rex::Range{0, 4});

  REX_SETTING(bool, mcla_gpu_ao_stable, true, "Diagnostic: the occlusion's noise stays as small in a big picture as in a small one: its blur reaches "
    "as far in the picture at 4K (7x7 pixels) as it does at 720 lines (3x3), the wide blur of the pixels "
    "that have no history follows, and the noise's shift from frame to frame is a lattice of 13 frames that "
    "any 12 consecutive frames cover evenly. The bounce light's a-trous filter has more iterations in a "
    "bigger picture and its history is clipped to a wider box. False: the first version's 3x3 blur and 5x5 "
    "wide blur at every size, its additive recurrence, its 2 a-trous iterations and its clip of 1.25 "
    "deviations, for comparing. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_ao_blue_noise, true, "Diagnostic: the ambient occlusion's, the bounce light's and the contact shadows' sampling noise (which direction and how far along it each pixel "
    "looks) comes from a blue noise tile that has no lattice in it, so what the blur and the average over frames leave of the noise is a fine grain no "
    "pattern can be read from. False: the first version's interleaved gradient noise, a diagonal lattice whose leftovers show as thin diagonal lines on "
    "roads and kerbs, for comparing. Live.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_ao_view, 0, "Diagnostic: shows a stage of the ambient occlusion as a grey picture instead of applying it "
    "(only while it is on): 1 the factor the picture is multiplied by (white: none), 2 the "
    "visibility, 3 the share of the light that is ambient, 4 the surface normals, 5 the distance "
    "(a log scale), 6 how much of the last frames each pixel kept (white: all it can, black: none, "
    "so it is new, a vehicle whose own motion is not known, or has no history yet; the history itself "
    "goes on as usual), 7 the occlusion's own part of the factor (the visibility with the ambient "
    "share, the strength and the distance fade; white: none), 8 the pixels it takes for vehicles "
    "(white). 0: "
    "off. Live.", rex::kDebugOnly, rex::Range{0, 8});

  REX_SETTING(u32, mcla_gpu_batch_draws, 0, "Submit the guest frame's command list to the GPU every this many prepared draws, unfenced, "
    "and continue in a new list (0: one submission per guest frame, the default). For measuring "
    "submission batching.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mcla_gpu_bloom_scale, true, "Fix: the glow of lights (the bloom) keeps the size the game gives it at render scales above 1x "
    "(a higher render resolution, or an upscaler to a 1080p or 4K output). The game blurs the bloom "
    "with taps a fixed number of pixels apart; at 2x or 3x the same taps reach half or a third as far "
    "on the screen, so a window's glow shrinks and the glow of a lamp or a tail light disappears. This "
    "makes each tap cover the pixels it stands for, so the glow looks as it does at 1x. At a render "
    "scale of 1x the picture is the same either way. Off: the game's own taps. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_car_chrome_occlusion, true, "Fix: the chrome of the player's car (the tailpipes, the rims, the badges and trim) is not lit by what the car's own body covers. "
    "The game's chrome shader looks up the sky in the environment map and adds the sky's ambient colour wherever the surface "
    "points, and nothing in it knows the bumper over a tailpipe, so the tips, which sit 2 to 7 cm under and behind the parts "
    "that cover them, glow as if lit from above. This marches two short rays from each chrome pixel through the picture of the "
    "car from the frame before (the car self-reflection's image): one along the reflection, one towards the sky, and darkens the "
    "reflection and the ambient where they hit a part of the car, by up to 90 percent. It runs wherever the car "
    "self-reflection runs (mcla_gpu_car_selfrefl) and needs the shader pack's variant file. Off: the game's own chrome. Live; "
    "the first time it shows, the graphics card builds its shader (a short stutter).", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_car_chrome_rt_others, true, "Diagnostic: where the graphics card can ray trace and the car self-reflection runs, the chrome of the OTHER cars (opponents, traffic: the tailpipes, "
    "badges and trim) is darkened under their own bodies from their real shape, as your own car's chrome is (mcla_gpu_car_chrome_occlusion): two "
    "short rays a chrome pixel against the cars in the ray traced scene (mcla_gpu_car_rt_cars), traced where the picture of the frame before shows "
    "the chrome. Off: their chrome takes the marched version (the picture of the car of the frame before), as before this. Needs "
    "mcla_gpu_car_chrome_occlusion and the other cars in the scene. Live.", rex::kDebugOnly);

  REX_SETTING(u64, mcla_gpu_car_dump, 0, "Debug: takes the triangles of every car the game draws in ONE frame out of the game's memory, puts them in world space with "
    "each draw's own matrices and writes them to car_dump_<frame>.obj next to the executable (one group per draw, for the car "
    "chosen by mcla_gpu_car_dump_id), with a census of the car draws (how many draws, vertices and triangles each car has and "
    "which shaders draw it) in the log under [car dump]. 0 (the default) is off. A number N dumps the first frame at or after the "
    "game's frame N that has a car in it. With the car self-reflections on (mcla_gpu_car_selfrefl_test=1) it also checks the "
    "triangles against the picture of the cars the self-reflections keep, and logs how much of the car they cover and how close "
    "their distances are. Park the car, switch the upscaler off and use the game's own view (not the garage or the pause menu). A "
    "new value dumps again. It costs nothing while it is off and one slow frame when it dumps.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_car_dump_id, 0, "Debug: which car mcla_gpu_car_dump writes to its OBJ file and checks first, by the number the game stamps into the stencil "
    "for it (1 to 23, handed out in drawing order each frame, so a car has no fixed number). 0 (the default) takes the player's "
    "car: the one nearest to the vehicle the player drives in the game's memory, else the one with paint draws nearest to the "
    "camera, else the one with the most body draws; the log says which. Live.", rex::kDebugOnly, rex::Range{0, 23});

  REX_SETTING(bool, mcla_gpu_car_frame_log, false, "Collects car draws and logs changes to the player draw list, mesh keys, and ray-traced car placement each frame. "
    "Also logs top-level reuse comparisons and camera input hashes for a single car in the main-camera scene. Never saved. Live.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_car_model_walk, 0, "Debug: every N-th guest frame (0 = off) reads the model data of every car the game has (the player's vehicle, the renderer's list of vehicles, every vehicle "
    "the game's draw call is made for: the cars the camera does not see too) straight from guest memory, down to each geometry's vertex and index buffer "
    "(address, stride, declaration, count, position element), bone index and bone palette, part matrix source and paint colours, and logs under [car model walk] "
    "how it compares with the draws of the frame: for a car the camera sees, how many of its walked geometries are a draw of the frame (matched), have no draw "
    "(walked-only) or how many draws of its have no geometry (drawn-only); for a car it does not see, how many geometries the walk found and whether their "
    "buffers look resident. Reads only, nothing is built from it and nothing is written in the guest. With this on the car draws are collected in every frame, "
    "whether a car effect asks for them or not. Never saved. Live.", rex::kDebugOnly, rex::Range{0, 3600});

  REX_SETTING(i32, mcla_gpu_car_rt_cars, -1, "Debug: how many OTHER cars (opponents, traffic, parked cars) the ray traced car effects see besides your own: your car's paint and chrome "
    "reflect a car driving alongside. -1 (the default): the graphics card's class decides (the nearest 4 within 20 m of your car on the High class, 2 within 14 m on "
    "the Mid class, none on the Low class); 0 turns the other cars off (your car alone, as it was); 1 to 8 asks for that many. Each car is built "
    "once into ray tracing structures (8 to 10 MiB at full detail) and a new car appears in parts over a few frames. Live.", rex::kDebugOnly, rex::Range{-1, 8});

  REX_SETTING(f64, mcla_gpu_car_rt_cars_match, 0.0, "Debug: how near, in metres, the centre of a car the camera sees must be to a car of the game's own list to be that car, for the cars the camera does not see "
    "(mcla_gpu_car_rt_cars_memory). 0, the default: 3 m. A fast car's draws lag its record, so a larger number matches it; cars side by side are 3.5 m apart. Live.", rex::kDebugOnly, rex::Range{0.0, 8.0});

  REX_SETTING(bool, mcla_gpu_car_rt_cars_memory, true, "Debug (the fix's own switch): the ray traced car effects also see the cars the camera does not (the car beside yours, out of the picture): a car that was "
    "drawn while it was near is remembered, and while it is not drawn it is placed again from the game's own list of cars. The same class limits apply "
    "(nearest cars, by distance to your car). off: only the cars drawn this frame. The reflection shows a remembered car in its paint where the model data gave it "
    "(mcla_gpu_car_rt_cars_model), else in a fixed grey in shade (its colour is not known while the camera does not see it). Live.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_car_rt_cars_model, 1, "Debug (the fix's own switch): the ray traced car effects see the cars the camera does not draw built from the cars' OWN MODEL DATA in the game's memory (the part "
    "table, each part's vertex and index buffers, the part matrices, the paint), not only from the draws a car once made. 0: off. 1 (the default): a car built from its "
    "model data only where no car placed from memory (mcla_gpu_car_rt_cars_memory) stands, and the paint colour of the car for the cars placed from memory. 2: the model "
    "data first: a car built from it wherever it is, a car placed from memory beside it is dropped. The same class limits apply (nearest cars, by distance to your car). Live.", rex::kDebugOnly, rex::Range{0, 2});

  REX_SETTING(f64, mcla_gpu_car_rt_cars_radius, 0.0, "Debug: how far from your car, in metres, another car may be to be seen by the ray traced car effects (0, the default: the graphics card's "
    "class decides, 20 m on the High class, 14 m on the Mid class). The reflection reaches another car 18 m (High) or 12 m (Mid) away (mcla_gpu_car_rt_hit_reach) and a car's half length is 2 m, so a car whose centre is farther than the radius cannot show in it. Live.", rex::kDebugOnly, rex::Range{0.0, 60.0});

  REX_SETTING(i32, mcla_gpu_car_rt_cars_traffic, -1, "Debug (the fix's own switch): how many TRAFFIC and PARKED cars the ray traced car effects see built from their own model data (mcla_gpu_car_rt_cars_model), besides the racers: the cars "
    "of the game's ambient list (the renderer's traffic client) that the camera does not draw this frame, ranked by their distance to your car within the class's radius. -1 (the "
    "default): the class's count (4 on the High class, 2 on the Mid class); 0 leaves the traffic out; 1 to 8 asks for that many. A traffic car's model is a fraction of a racer's "
    "(one low detail drawable), so the count is cheap. A traffic car is placed only after its bone matrices have been checked against the draws of a traffic car the camera sees. Live.", rex::kDebugOnly, rex::Range{-1, 8});

  REX_SETTING(bool, mcla_gpu_car_rt_cars_wheels, true, "Debug (the fix's own switch): a racer the camera does not draw is built WITH its four wheels (the tyre and the rim from the game's wheel manager, placed by the vehicle's own wheel "
    "matrices, steer and spin included), not the body and the parts alone. The wheels are placed only after their placement has been checked against the draws of the cars the "
    "camera sees. off: no wheels. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_car_rt_cars_parked, true, "Debug (the fix's own switch): a traffic or PARKED car that the camera sees but no draw claims (the game gives a vehicle stencil ID to a car that moves; a parked car has none, so the draw path "
    "never takes it) is built into the ray traced car scene from its own model data like a car the camera does not see, so the player's reflections show the parked cars in front of the camera as well as the ones behind it. "
    "Within the traffic count of mcla_gpu_car_rt_cars_traffic and the radius of the graphics class, nearest first. Needs mcla_gpu_car_rt_cars_model. off: a car the camera sees is left to the draw path, as before. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_car_rt_parked_paint, true, "Debug (the fix's own switch): the PARKED cars' own ray traced paint reflections. A parked car writes no vehicle stencil ID, so its paint kept the game's reflections "
    "while the player's paint reflected it. With this on, the car's texels in the car history image are marked by its box and depth (a negative distance), its parts carry the traffic paint's bit, and its paint draw is "
    "given the constants of a still car, so the opponents' ray traced pass traces the parked car's paint like a moving traffic car's and the player's reflections show its exact colour. Within the traffic count of "
    "mcla_gpu_car_rt_cars_traffic and the share of mcla_gpu_car_rt_traffic_refl; needs mcla_gpu_car_rt_cars_parked. off: a parked car is reflected but keeps the game's paint, as before. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_rt_scene_independent_cars, true, "Place other cars in the ray-traced scene when the player's car is out of view. Live.", rex::kDebugOnly);

  REX_SETTING(std::string, mcla_gpu_rt_shadows, "off", "Traces sun shadows from city geometry. Needs ray queries. Live.", rex::Allowed("auto", "off", "high", "ultra"));

  REX_SETTING(f64, mcla_gpu_city_rt_sun, 3.0, "Debug: the size of the sun's disc for the ray traced city shadows, as a multiple of the real sun (0.53 degrees across), 0.25 to "
    "16. The real sun makes a penumbra 6 cm wide for a caster 10 m away; the few rays of a pixel and the filter turn that into noise farther off, so the default is 3. "
    "Live.", rex::kDebugOnly, rex::Range{0.25, 16.0});

  REX_SETTING(i32, mcla_gpu_city_rt_rays, 0, "Debug: rays a pixel for the ray traced city shadows, 1 to 8; 0 (the default) is the level's (high 2, ultra 4). Live.", rex::kDebugOnly,
    rex::Range{0, 8});

  REX_SETTING(std::string, mcla_gpu_city_rt_alpha, "exact", "Debug: what the ray traced city shadows do with the city's cut-out triangles (fences, grates, neon cut-outs: "
    "4% of the city, kept apart in the city pack). exact (the default) reads the cut-out texture's alpha where the ray meets the triangle, from the city hit data and the "
    "city textures, and blocks the ray where it reaches mcla_gpu_city_rt_alpha_ref; where those are not built or the texture is not loaded yet it does what stochastic does. "
    "exclude leaves the cut-outs out, opaque makes them solid, stochastic makes half of the rays that meet one a blocker, chosen by a hash, which the filter and the "
    "upscaler average into a half tone. Live.", rex::kDebugOnly,
    rex::Allowed("exact", "exclude", "opaque", "stochastic"));

  REX_SETTING(f64, mcla_gpu_city_rt_alpha_ref, 0.5, "Debug: the alpha at or above which a cut-out texel blocks a ray in the exact mode of mcla_gpu_city_rt_alpha, 0.02 to 0.98 "
    "(the game's alpha test keeps a texel above its reference, mostly 0.5 for the city's cut-outs; the city pack does not know a draw's own). Live.", rex::kDebugOnly,
    rex::Range{0.02, 0.98});

  REX_SETTING(bool, mcla_gpu_city_rt_alpha_view, false, "Debug: with the exact mode of mcla_gpu_city_rt_alpha, shows through the contact shadows' view 7 "
    "(mcla_gpu_contact_shadows_view) which way each pixel's sun rays went through the cut-outs: white no cut-out met, 0.7 decided by the texture's alpha, 0.35 decided by the "
    "stochastic rule (no hit data, or the texture not loaded yet); the log says every 120 frames how many candidates were decided each way, how many blocked, and the "
    "levels read. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_city_rt_build_budget, true, "Spread city ray tracing builds across frames and keep sectors longer near the streaming boundaries. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_city_rt_distance_view, false, "Debug: replace city sun visibility with the nearest accepted hit along the centre of the sun disc. "
    "In the contact shadows' view 7, black is untraced, white is a miss, and grey encodes 0 to 8 metres. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_city_rt_fixed_selection, true, "Use fixed city ray tracing build limits and charge sectors by their triangle count. Changing this refills the city streaming ring. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_city_rt_car_coverage, true, "Trace city sun shadows on vehicles and include cars within 150 metres of the camera in the ray tracing scene. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_city_rt_window_rule, true, "Leave the player's cabin, seen through its windows, out of the city sun shadows' trace: the glass is drawn without depth, so tracing the cabin puts the roof's and the buildings' edges on the windows. Off traces it as before, to compare. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_city_rt_compaction, true, "Compact static city ray tracing structures to save memory. Changes apply to future compaction work. Start a fresh session for a memory comparison.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_rt_tlas_reuse, true, "Reuse the frame slot's ray tracing top level when its ordered instances and bottom level generations match. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_rt_tlas_fast_build, false, "Prefer building ray tracing top levels faster. Use this to compare build and trace times with the default fast trace mode. Live.", rex::kDebugOnly);

  REX_SETTING(f64, mcla_gpu_city_rt_radius, 0.0, "Debug: override the full-detail radius of the city RT structures in metres. Zero uses 300 metres at High and 600 at Ultra. The far radius reaches at least four times as far. Live.",
    rex::kDebugOnly, rex::Range{0.0, 1500.0});

  REX_SETTING(f64, mcla_gpu_city_rt_range, 0.0, "Debug: the farthest from the camera that ray traced city shadows are applied to, in metres, up to 1000; 0 (the default) is as far "
    "as the structures are the full detail the game drew there (never more than 700 m). A smaller number shows where the game's own shadows stand. Live.",
    rex::kDebugOnly, rex::Range{0.0, 1000.0});

  REX_SETTING(bool, mcla_gpu_city_rt_films, false, "Debug: traces the city's sun shadows in the game's films too. Off (the default), a film is lit by the game's own sun shadows, as its people are meant to be. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_city_rt_check, false, "Debug: proves the city's ray tracing structures on a graphics card that has them. Instead of the sun's rays, one ray is "
    "traced from the camera through every city pixel of the occlusion's linear depth image and the hit's distance is compared with the pixel's; the log says every 120 "
    "frames, under [city rt shadow], how many pixels hit, how many are within 1% and 5% of the depth, and the error's median and 95th percentile. Needs "
    "mcla_gpu_rt_shadows on and the contact shadows on. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_city_rt_view, false, "Debug: with mcla_gpu_city_rt_check on, shows the check's picture through the contact shadows' view 7 "
    "(mcla_gpu_contact_shadows_view): white within 1% of the depth image's distance, grey within 5%, black otherwise (a miss or a wrong distance). Live.", rex::kDebugOnly);

  REX_SETTING(std::string, mcla_gpu_city_hit_data, "off", "Debug: asks for the city's hit data (the texture coordinates, vertex colours and materials of the city, in the GPU pool the structures are built over: mcla_city_hit.v1.pack beside the city pack) without any effect reading it, to test the pool: off (the default), high or ultra, which also brings the city's structures at that level (and, with no car in the picture, the city alone in the top level). The log says under [city hit] and [rt scene]. A hit file that is missing or stale leaves it off. Live.", rex::kDebugOnly,
    rex::Allowed("off", "high", "ultra"));

  REX_SETTING(std::string, mcla_gpu_city_hit_textures, "off", "Debug: with mcla_gpu_city_hit_data on, asks for the city's textures to be resident as well, to test the loader without an effect reading them: off (the default), alpha (the cut-outs' textures of the sectors in the ring, what the ray traced shadows' exact alpha reads) or all (every texture of the sectors in the ring, what the reflections will read). The file is mcla_city_tex.v1.pack beside the hit file. The log says under [city tex] (the first texture, the video memory's pressure) and the city ray tracing census line has the textures' slots and accounted memory. Live.", rex::kDebugOnly,
    rex::Allowed("off", "alpha", "all"));

  REX_SETTING(bool, mcla_gpu_city_hit_probe, false, "Debug: with mcla_gpu_city_hit_data on, a compute pass reads the city hit data's pool and tables through the ray tracing descriptor set every frame, the way the hit shading will, and every 240 frames the log says under [city hit] whether what it read is what was copied (a checksum of every block, the sector table's rows, the first material and texture rows). The proof of the pool's offsets and bindings on this backend. Live.", rex::kDebugOnly);

  REX_SETTING(std::string, mcla_gpu_rt_reflections, "off", "Traces streets and buildings reflected in car paint up to 150 m away. City in Car Paint RT needs car self-reflections RT and the city data. Live.", rex::Allowed("auto", "off", "on", "high", "ultra"));

  REX_SETTING(bool, mcla_gpu_city_refl_screen, true, "Debug: with mcla_gpu_rt_reflections on, a reflected point that is in the picture takes the picture's own colour (the game's lighting, foliage and "
    "lamps as drawn). false: every reflected point is shaded from the city's own materials, for comparing. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_city_refl_coat, true, "Debug: with mcla_gpu_rt_reflections on, a reflection of the city is a mirror's, as a reflection of another car is: sharp, with the paint's clear coat "
    "layer over it, so that what is in it can be told at a glance. false: the paint's soft cone alone. Live.", rex::kDebugOnly);

  REX_SETTING(f64, mcla_gpu_city_refl_reach, 0.0, "Debug: override the reach of city reflection rays in metres. Zero uses 150 metres at High and 1000 at Ultra. Live.", rex::kDebugOnly, rex::Range{0.0, 3000.0});

  REX_SETTING(i32, mcla_gpu_city_refl_view, 0, "Debug: with mcla_gpu_rt_reflections on, replaces the colour a city hit shows in the car paint's ray traced image (look at it through "
    "mcla_gpu_car_selfrefl_view 2): 1 where the colour comes from (green the picture's own, red shaded, yellow both), 2 the kind of surface it hit (a ramp "
    "over the G-buffer's classes); 0 (the default) the colour. Live.", rex::kDebugOnly, rex::Range{0, 2});

  REX_SETTING(bool, mcla_gpu_city_refl_chrome, true, "Debug: with mcla_gpu_rt_reflections on, the player's chrome (the tailpipes, the badges, the trim) reflects the city and the cars beside it from the ray traced "
    "image, as the paint does, instead of only being darkened where the car's own parts cover it. false: the chrome as before. Live (the chrome's shader changes at the next draw).", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_city_refl_glass, true, "Debug: with mcla_gpu_rt_reflections on, the player's car windows reflect the city and the cars beside it: a ray traced pass adds the mirror "
    "reflection over the glass by its Fresnel (more at a grazing view), on top of the game's own. false: the glass as before. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_city_refl_lamps, true, "Debug: with mcla_gpu_rt_reflections on, a point of the city that a reflection ray hit (in the car paint, the chrome, the other cars' paint and the glass) is lit by "
    "the street lamps and the fill lights around it, and lamp lenses, signs and lit windows glow by the world's lamp schedule (the ray tracing world frame's lamp grid, 96 lamps and a cap on their light), "
    "so a night street reflects lit lamps, signs and windows. false: the reflections as before (no lamp light on a hit, the glow by the sun's height). Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_city_refl_world_light, true, "Debug: with mcla_gpu_rt_reflections on, a point of the city that a reflection ray hit (in the car paint, the chrome, the other cars' paint and the glass) is lit by "
    "the world's light: the sun's direction and colour, the ambient, the sky and the environment map of the street the picture shows (the ray tracing world frame's), not by the constants of the car's own draws, "
    "whose sun is a rig of its own. false: the car's draws' light, as before. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_car_rt_check, false, "Debug: proves the player's car as ray tracing structures (car_rt_scene.h) on a graphics card that has them (Direct3D 12 with "
    "DirectX Raytracing 1.1, Vulkan with ray queries). After the ambient occlusion's passes one ray is traced from the camera through every vehicle pixel of its "
    "linear depth image and the hit's distance is compared with the pixel's; the log says every 120 frames, under [car rt], how many "
    "vehicle pixels the structures cover and how far the distances are apart. Only the pixels the scene is meant to hold are traced: "
    "the player's car and the other cars the frame kept (mcla_gpu_car_rt_cars); the pixels of other cars are counted apart as not in "
    "the scene by design (the driver is in the player's count and shows as a miss). It "
    "needs the ambient occlusion on, and it asks for the car's meshes to be built. Costs a ray a vehicle pixel; never saved. Live.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_car_rt_masks, 0, "Debug: how the car's parts are told apart in the top level: 0 the tyres by their shader and glass by being drawn after the world's "
    "first draw (only in a frame where some of the car's draws are and some are not: where all are, nothing is glass), 1 every part "
    "that is no tyre is a body. Live.", rex::kDebugOnly, rex::Range{0, 1});

  REX_SETTING(bool, mcla_gpu_car_rt_opp_refl, true, "Debug (the fix's own switch): where the graphics card can ray trace and the car self-reflection runs, the OPPONENTS' cars (the cars beside yours that the game draws with the same paint "
    "shader: mcla_gpu_car_rt_cars says how many are in the scene) reflect the cars round them (yours, the other opponents and their own wings and mirrors) from their real shape, as "
    "yours does. Off: their paint takes the screen-space version, as before. Needs the ray traced car self-reflection (mcla_gpu_car_selfrefl_rt) and the other cars in the scene. Live.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_car_rt_opp_refl_rays, 0, "Debug: samples per traced opponent paint texel. 0 or 4 uses the full cone, 2 the outer pair, and 1 the mirror ray. The city reflection level can cap this count. Live.", rex::kDebugOnly, rex::Range{0, 4});

  REX_SETTING(i32, mcla_gpu_car_rt_opp_refl_texels, 0, "Debug: the work the opponents' ray traced reflection may spend a frame, in thousands of image texels of the cars' screen rectangles at the full cone of rays (0, the default: "
    "500 on every supported device). The budget limits admission by projected rectangle size. "
    "Each admitted car uses the selected sample count. Live.", rex::kDebugOnly, rex::Range{0, 8000});

  REX_SETTING(bool, mcla_gpu_car_rt_hit_shading, true, "Debug (the fix's own switch): where the graphics card can ray trace and the car self-reflection runs, a reflection ray that hits ANOTHER car shows the part in its own material: its paint "
    "colour (the gradient of the paint's constants, the livery over it), its diffuse texture, the sun and the sky's light on it, the environment map's reflection, and the lamps lit at night. Where "
    "the camera sees the part its own colour in the picture is used as before. Off: a part the camera does not see takes the stand-in colour (the colour the camera sees of that car, in shade, or "
    "its paint), as before. Needs the other cars in the scene (mcla_gpu_car_rt_cars). Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_car_rt_hit_shadow, true, "Debug: the shaded hit on another car casts one ray towards the sun against the cars of the scene, so that a car's own shadow falls on itself and on its neighbour (the world's shadows "
    "come from the game's cascades: mcla_gpu_car_rt_hit_cascade). Off: the sun lights every part that faces it, but for the world's shadows. Live.", rex::kDebugOnly);

  REX_SETTING(f64, mcla_gpu_car_rt_hit_gain, 1.0, "Debug: the brightness of the shaded hits on other cars against the colours the camera sees (1, the default). A flank that is too bright or too dark against the part of the same car "
    "the camera sees: move it. Live.", rex::kDebugOnly, rex::Range{0.0, 8.0});

  REX_SETTING(f64, mcla_gpu_car_rt_hit_ambient, 1.0, "Debug: the share of the frame's ambient light (the cars' own pixel constants) in a shaded hit on another car (1, the default). Live.", rex::kDebugOnly, rex::Range{0.0, 8.0});

  REX_SETTING(f64, mcla_gpu_car_rt_hit_spec, 1.0, "Debug: the share of the environment map's reflection (the game's own 512x256 map, read at the reflected direction and scaled by the fresnel) in a shaded hit on another car (1, the "
    "default). Live.", rex::kDebugOnly, rex::Range{0.0, 8.0});

  REX_SETTING(f64, mcla_gpu_car_rt_hit_detail, 1.0, "Debug: the detail of the shaded hit on another car (the car the reflection shows): the sky's openness (one ray from the hit towards the sky: a flank between two cars is darker), the contact with the ground "
    "(the lowest half metre of the car is darker), the clear coat's image of the sun by day and of a street lamp at night (a bright streak along a shoulder or a roof edge), and what each kind of part "
    "keeps of the ambient light. 1, the default; 0 is the shading as it was, above 1 makes the glints stronger. Live.", rex::kDebugOnly, rex::Range{0.0, 4.0});

  REX_SETTING(f64, mcla_gpu_car_rt_hit_reach, 0.0, "Debug: how far, in metres, the ray traced car reflection reaches to find ANOTHER car (0, the default: by the graphics card's class, 18 m on the High class and 12 m on the Mid class; at most 20). "
    "The weight of a hit falls over this from three quarters of it (0.7 on the Mid class). Your own car's parts keep mcla_gpu_car_selfrefl_rt_length (4 m). A car is in the scene only within this reach and two metres of yours "
    "(mcla_gpu_car_rt_cars_radius moves that). Live.", rex::kDebugOnly, rex::Range{0.0, 20.0});

  REX_SETTING(f64, mcla_gpu_car_rt_clearcoat, -1.0, "Debug: the clear-coat ray of the ray traced car reflection: one more ray along the exact mirror direction (no cone, no filter) beside the glossy cone, added to it by a share that follows the paint's "
    "fresnel, so that a car beside yours reads sharp in its paint (the way a clear coat does) on top of the glossy base. -1 (the default): by the graphics card's class (on the High class, off on the Mid class); "
    "0 off; above 0 on at that strength (1 is the High class's). Live.", rex::kDebugOnly, rex::Range{-1.0, 4.0});

  REX_SETTING(bool, mcla_gpu_car_rt_coat_layer, true, "Debug (the fix's own switch): the paint adds the clear coat's layer over the reflection of ANOTHER CAR in the ray traced image: the car's colour by the coat's own fresnel "
    "(0.07 at N.V 0.5, 0.20 at 0.3, 0.36 at 0.2), so that a car beside yours reads in your door at the strength a real clear coat gives it (the game's own paint reflects a few percent of what it "
    "reflects at a grazing view). Off: the car replaces the environment's reflection as before, which is as weak as the environment's. Your own car's parts are untouched either way. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_car_rt_hit_calibrate, true, "Debug (the fix's own switch): the shaded colour of another car's hidden parts is brought to the game's own exposure: where the reflection ray hits a part of another car's paint that the "
    "camera sees, the pass also shades it by its model and compares the brightness with the game's colour there, and the shading's gain follows (about a window of twenty frames: it follows the hour). Off: the model's own "
    "light, which does not follow the hour. The census line in the log ([car rt refl] hits) says the difference either way. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_car_rt_hit_cascade, true, "Debug: the shaded hit on another car also reads the game's own sun shadow map (its cascades) at the point, so that the reflected car stands in the light of the scene: the shade of buildings, trees "
    "and bridges falls on it as it falls on the road. Off: only the cars' own shadows (mcla_gpu_car_rt_hit_shadow). Needs the volumetric light on (it reads the cascades the game draws). Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_car_rt_lamps, true, "Debug (the fix's own switch): the lenses of the other cars in a ray traced reflection (the tail lights of the car beside yours, the headlights of the car behind) glow as the game's own lamps say: "
    "each lamp's light point (19 kinds a car: head, brake, tail, turn, reverse, police) says whether it is on and how strongly, and the lens it stands in glows by it, so a brake lamp, a lamp that is off and "
    "a turn signal's dark half-period are told apart, and nothing glows by day. A lens no lamp stands in keeps the old guess from the colour of the sun. Off: every lens at that guess. Live.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_car_rt_traffic_refl, -1, "Debug (the fix's own switch): the paint of the TRAFFIC and parked cars (the cars of the city's streets, drawn with the game's cheap ambient paint) reflects the cars and the street round it in a ray traced "
    "reflection from their real shape, as the opponents' paint does: the car beside yours at a red light shows yours in its door. -1 (the default): by the graphics card's class (on the High class with 40 percent of the "
    "opponents' ray budget and cars up to 45 m away, on the Mid class with 25 percent and 30 m, off where there is no ray tracing); 0: off, the traffic's paint keeps the game's reads; 1 to 100: on at that percent of the "
    "budget (a car beside the player is always traced). Needs the ray traced opponents' reflection (mcla_gpu_car_rt_opp_refl). Live.", rex::kDebugOnly, rex::Range{-1, 100});

  REX_SETTING(f64, mcla_gpu_car_rt_paint_gamma, 2.0, "Debug: the game's paint colours (what the player picks: an orange is 0.90, 0.49, 0.20) are raised to this power to be the colour the paint's light makes of them, for the "
    "colour another car shows in the ray traced reflection where the camera does not see the car (its paint, from the game's customisation record). 2: about what the "
    "game's own paint does (a car of colour 0.22 is black). 1: the colours as they are (paler, more grey). Live.", rex::kDebugOnly, rex::Range{1.0, 3.5});

  REX_SETTING(f64, mcla_gpu_car_rt_paint_lit, 0.8, "Debug: how bright a paint of colour 1 is lit in the open, in the paint's units (a shader's output), for the colour another car shows in the ray traced reflection where "
    "the camera does not see the car; the reflection's own shade (0.4) is applied to it for a part in shade. 0.8: the estimate from the pictures. Larger makes the "
    "neighbouring cars brighter in the reflection. Live.", rex::kDebugOnly, rex::Range{0.02, 4.0});

  REX_SETTING(i32, mcla_gpu_car_rt_view, 0, "Debug: shows the car ray tracing check's picture over the scene (only while mcla_gpu_car_rt_check is on): 1 the error of each "
    "vehicle pixel's hit (green below 2%, yellow at 2%, red from 10%, magenta: nothing hit, grey-blue: a car outside the scene by design), "
    "2 the hit's normal as colour (x right, y up, z forward, times 0.5 plus 0.5), 3 another car's paint as the reflection pass reads it from the instance table (the "
    "hue of the car's paint row on its pixels; purple: the car has no paint row). With the check on the log also says whether the shader read the paint rows the host wrote "
    "(\"paint probe\"). 0: off. Live.", rex::kDebugOnly, rex::Range{0, 3});

  REX_SETTING(std::string, mcla_gpu_car_selfrefl, "auto", "Car self-reflections: your car's paint reflects its own body, which the game's paint does not: the wing shows in the trunk lid "
    "and the mirror in the door, and the reflection is darker where the body shades it, under a spoiler or in a wheel arch, and it "
    "also shows the car's own colour in the reflection. on is the one level; off leaves the game's paint as it is. Legacy auto uses "
    "On. Costs the graphics card a little while it is on (about 0.1 ms a frame at 4K on an RTX 5080). It works in the game, behind "
    "the pause menu and in the garage, not on the map. Live.", rex::Allowed("auto", "off", "on"));

  REX_SETTING(f64, mcla_gpu_car_selfrefl_full, 0.25, "Diagnostic: the share of the car self-reflection ray's points that, all inside a part of the car, take the whole hit "
    "(0.25: 3 of the 12). A smaller one makes every hit heavier and the outline of a part a steeper step, a larger one lighter and "
    "softer. Live.", rex::kDebugOnly, rex::Range{0.05, 1.0});

  REX_SETTING(f64, mcla_gpu_car_selfrefl_gain, 1.0, "Diagnostic: a multiplier on the brightness of the car's own colour in its reflection (1: the target's exponent bias "
    "taken out, which is the paint's own units; unverified: raise it if the reflection of the car looks too dark). Live.", rex::kDebugOnly, rex::Range{0.0, 16.0});

  REX_SETTING(i32, mcla_gpu_car_selfrefl_history, 0, "Diagnostic: the size of the car self-reflection's history image: 0 the rule (half of the render size for the occlusion-only "
    "test level and from 2560 pixels across, the full size otherwise), 1 the full render size, 2 half of it in each direction (a quarter "
    "of the memory and of the pass's work). Live.", rex::kDebugOnly, rex::Range{0, 2});

  REX_SETTING(f64, mcla_gpu_car_selfrefl_length, 2.0, "Diagnostic: how far the car self-reflection's ray goes, in the game's world units (about metres). Live.", rex::kDebugOnly, rex::Range{0.2, 6.0});

  REX_SETTING(std::string, mcla_gpu_car_selfrefl_rt, "off", "Reflects parts of a car in its own paint using ray tracing. Needs car self-reflections and ray queries. Live.", rex::Allowed("auto", "off", "on"));









  REX_SETTING(i32, mcla_gpu_car_selfrefl_rt_denoise, 2, "Diagnostic: the passes of the filter that takes the grain out of the soft edge of a part of your car reflected in another (the ray traced car "
    "self-reflection) before the paint reads it: 2 (the default) two passes, 1 one pass, 0 none (the raw trace, to compare with). Each pass is "
    "applied only where the soft edge is wide enough to have grain, so a sharp edge stays sharp; there is none for a gloss of 0. Live.", rex::kDebugOnly, rex::Range{0, 2});
  REX_SETTING(bool, mcla_gpu_car_history_tiles, true, "Capture car reflection history in stencil tiles and reuse their coverage in RT paint. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_car_rt_paint_one_ray, true, "Debug: trace one reflection ray per car paint texel, accumulate it over time, and skip background writes to car history. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_car_selfrefl_rt_resolve, false, "Debug: trace the full glossy cone and filter narrower reflections on player paint when the built-in filter runs. Live.", rex::kDebugOnly);

  REX_SETTING(f64, mcla_gpu_car_selfrefl_rt_gloss, 2.5, "Diagnostic: the half angle, in degrees, of the cone the ray traced car self-reflection casts its rays over: the paint's gloss. A part of "
    "your car reflected in another has an edge as soft as the cone is wide at its distance (2.5 degrees: about a hand's width at 1 m); 0 is a perfect "
    "mirror (one ray, a razor edge). Live.", rex::kDebugOnly, rex::Range{0.0, 12.0});

  REX_SETTING(f64, mcla_gpu_car_selfrefl_rt_length, 4.0, "Diagnostic: how far the ray traced car self-reflection's ray reaches, in the game's world units (about metres); what it finds weighs "
    "less from 0.6 of it and nothing at it. Live.", rex::kDebugOnly, rex::Range{0.5, 20.0});

  REX_SETTING(i32, mcla_gpu_car_selfrefl_rt_parts, 23, "Diagnostic: the parts the ray traced self-reflection's ray can hit, a sum of: 1 your car's body, 2 its glass, 4 its tyres, 8 its "
    "driver, 16 the other cars beside it (opponents, traffic, parked cars; mcla_gpu_car_rt_cars says how many are in the scene). 23 (the "
    "default): the body, the glass, the tyres and the other cars. 7 is your car alone. Live.", rex::kDebugOnly, rex::Range{1, 31});

  REX_SETTING(i32, mcla_gpu_car_selfrefl_source, 0, "Diagnostic (car self-reflections, shared screen products): where the history pass takes the scene colour from. 0: the shared colour_post where the "
    "frame has it at the picture's size (another effect wanted it), else the main colour target's own planes. 1: always the main colour target's planes "
    "(the old path). 2: as 0, and the car self-reflection asks for the shared colour_post itself, so that the same pictures can be compared with 1 without "
    "a reflections effect (the bytes of the history image are the same). Live.", rex::kDebugOnly, rex::Range{0, 2});

  REX_SETTING(i32, mcla_gpu_car_selfrefl_steps, 12, "Diagnostic: the points on the car self-reflection's ray, 4 to 24 (the cost is one texture read each, and three more for "
    "each segment between two points that holds the outline of a part; they are closer together near the car's surface, and "
    "the step the weight makes at a part's outline is a point's share of the whole hit). Live.", rex::kDebugOnly, rex::Range{4, 24});

  REX_SETTING(f64, mcla_gpu_car_selfrefl_strength, 1.0, "Diagnostic: the most of the reflection the car self-reflection takes over, 0 to 1. Live.", rex::kDebugOnly, rex::Range{0.0, 1.0});

  REX_SETTING(i32, mcla_gpu_car_selfrefl_test, 0, "Diagnostic: forces the car self-reflections (mcla_gpu_car_selfrefl) to a level whatever the setting says, for a test "
    "or a comparison. 0: follow the setting (the default). 1: the specular occlusion alone, the reflection is darkened where "
    "a short ray along it passes just behind a part of the car (the setting has no such level: it costs the same as 2). "
    "2: the full effect, the same, and the car's own colour of the previous frame is reflected there (what the setting on does). "
    "Needs the shader pack's "
    "car_selfrefl variant and the motion blur draw's camera. Live.", rex::kDebugOnly, rex::Range{0, 2});

  REX_SETTING(f64, mcla_gpu_car_selfrefl_thickness, 0.3, "Diagnostic: how far behind a part of the car's surface (as the previous frame saw it) a ray point still hits it, "
    "in the game's world units; the weight of a point is full up to half of it and falls to nothing at it. Live.", rex::kDebugOnly, rex::Range{0.02, 1.0});

  REX_SETTING(i32, mcla_gpu_car_selfrefl_view, 0, "Diagnostic: shows a stage of the car self-reflection instead of the paint (only while the car self-reflections are on): "
    "1 the weight of the hit, 2 the colour the ray found, 3 the paint's baked vertex occlusion, 4 the state of the trace "
    "(red: the point is not found in the previous frame, blue: the ray left the picture, green: no hit, yellow: a hit, "
    "orange where the march's hit is probably the hidden face of a part, the brighter the more of the reflection it takes), 5 the "
    "ray traced image at the paint's pixel (purple: no image this frame, cyan: no data there, so the march ran, green: no hit, "
    "yellow: a hit on the player's own part, orange: on another car), 6 the clear coat's layer's amount (its fresnel by the share of the hit on another car, white is 1), "
    "7 what that layer adds (the other car's colour by the amount). 2 is the ray traced reflection alone at full intensity. 0: off. Live.", rex::kDebugOnly, rex::Range{0, 7});

  REX_SETTING(std::string, mcla_gpu_car_shadow_map, "auto", "Player car shadows: with SUN SHADOWS RT in use the body blocks sky and sunlight on the road (without it the original shadow under the car is kept), with a detailed sun shadow on the car and beside it. "
    "High draws the detailed shadow into a 1024-square map and Ultra into a 2048-square map. Off restores the original body shadow. Live.", rex::Allowed("auto", "off", "high", "ultra"));

  REX_SETTING(bool, mcla_gpu_car_shadow_map_owns, true, "Diagnostic: while the car shadow map is drawn and the contact shadows are at full strength "
    "(the sun 12 degrees up or more, a dry road), the game's sun shadow maps no longer draw the player's car, so its shadow on "
    "the world is the car shadow map's alone and has no second edge of the game's low-detail one. Off: the game draws the "
    "car into them as it always does. Live.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_car_shadow_map_view, 0, "Diagnostic: 1 draws the car shadow map in a square in the lower left corner of the picture (grey by depth, near the sun "
    "bright; dark blue where nothing of the car is), while the map is drawn. 0: off. Live.", rex::kDebugOnly, rex::Range{0, 1});

  REX_SETTING(std::string, mcla_gpu_light_shadows, "auto", "Light shadows: shadows from headlights (and later street lamps). The game draws no shadow from a light that is not the sun; this "
    "draws the scene's opaque objects again from the lights, depth only, into small maps (768 by 768 texels on medium, 1024 by 1024 "
    "on high, 1280 by 1280 on ultra: a texel is 1 to 2 cm wide 10 m from the car), and the lights' light reads them. medium shadows "
    "your car's headlights and the nearest other car's, with one map for each car; high gives your car a map for each headlamp, so a "
    "pole in front of it casts a shadow from each of its two lamps, and the nearest other car still has one; ultra also shadows the "
    "next nearest car, gives all three cars a map for each lamp, and is sharper. off, medium, high, ultra or legacy auto (Medium). It "
    "only runs while a headlight is lit, in the game view. Costs graphics card time and render thread time (the frame's opaque draws "
    "once more for each map) and 9 MiB (medium), 24 MiB (high) or 75 MiB (ultra) of video memory. Live.", rex::Allowed("auto", "off", "medium", "high", "ultra"));

  REX_SETTING(i32, mcla_gpu_headlight_shadow_test, 0, "Diagnostic: 1 makes a headlight shadow map from a light of its own at the camera (shining where the camera looks, 35 degrees wide, 40 m), "
    "whenever no car's headlight is lit, so that the maps can be looked at by day with mcla_gpu_headlight_shadow_view 1: the map from the camera's own "
    "point of view shows the same scene as the main view, which tells the replay's matrices are right. Nothing reads such a map: no light is shadowed "
    "by it. The setting itself must not be off. 0: off. Live.", rex::kDebugOnly, rex::Range{0, 1});

  REX_SETTING(i32, mcla_gpu_headlight_shadow_view, 0, "Diagnostic: 1 draws the headlight shadow atlas in a rectangle in the lower right corner of the picture (grey by distance from the "
    "lamps, near bright; dark blue where nothing was drawn; the tiles are framed), while the maps are drawn. 0: off. Live.", rex::kDebugOnly, rex::Range{0, 1});

  REX_SETTING(i32, mcla_gpu_headlight_shadow_skip, 0, "Diagnostic: draws left out of the headlight shadow maps, a sum of 1 plain opaque draws, 2 alpha tested ones (foliage, fences), 4 skinned ones "
    "(people), 8 vehicles' parts. 0: none left out. For finding which kind a wrong shadow comes from. Live.", rex::kDebugOnly, rex::Range{0, 15});

  REX_SETTING(i32, mcla_gpu_headlight_shadow_cull, 0, "Diagnostic: which faces the headlight shadow maps draw. 0: the faces turned from the light (front faces culled where the game culls back "
    "faces; the default), 1: both faces, 2: the game's own. A pipeline is made for each, so a change takes a moment to build. Live.", rex::kDebugOnly, rex::Range{0, 2});

  REX_SETTING(i32, mcla_gpu_headlight_shadow_views, 0, "Diagnostic: how many views each shadowed car gets in the headlight shadow maps. 1: one for the car (made from the middle of its two lamps: "
    "the first version's); 2: one for each headlamp (a pole in front of the car casts two shadows). 0: the level's own (medium: one for each car; high: one for each lamp of your car and one for the other car; ultra: one for each lamp of every shadowed car). "
    "A change remakes the atlas. Live.", rex::kDebugOnly, rex::Range{0, 2});

  REX_SETTING(f64, mcla_gpu_headlight_shadow_bias, 1.0, "Diagnostic: a factor on the depth bias the headlight shadows' lookup subtracts from a surface's distance from the lamps before it "
    "compares (the map's own slope bias is fixed). Larger: fewer speckles on surfaces that face the lamps and shadows that detach from what casts them. "
    "Live.", rex::kDebugOnly, rex::Range{0.05, 40.0});

  REX_SETTING(i32, mcla_gpu_headlight_shadow_cone, 1, "Diagnostic: 1 (the default) leaves out of each headlight shadow map the draws whose place is outside the lamps' view (the view's cone and "
    "reach, with a margin for how far a thing reaches from its place: 7 m for a car, 40 m for anything else), before their constants are copied. 0 draws "
    "every collected draw into every map. For measuring what the cull saves and for finding a shadow the cull took away. Live.", rex::kDebugOnly, rex::Range{0, 1});

  REX_SETTING(i32, mcla_gpu_headlight_shadow_skirt, 1, "Diagnostic: 1 (the default) draws each vehicle part a second time into the headlight shadow maps, 0.22 m lower and 0.6 m farther "
    "along the light, which puts the underbody on the road and closes the gap under a car that a low lamp shines through (without it the road behind a car is "
    "lit through the ground clearance except where the tyres block: a few thin stripes instead of the car's shadow). 0 draws the car once. Live.", rex::kDebugOnly, rex::Range{0, 1});

  REX_SETTING(f64, mcla_gpu_headlight_shadow_lamp_cm, 7.0, "Diagnostic: the radius, in centimetres, of the headlamp the headlight shadows' penumbra is worked out for (the first version: 7, a lens about 14 cm across). "
    "A shadow gets softer with its distance from what casts it by 2 R L / w (L metres behind a blocker that is w metres from the lamp): 1.3 cm at 1 m and 8.8 cm at 7 m behind a pole 9 m away for 7. "
    "Larger is softer, and the kernel it asks for is cut by the footprint (mcla_gpu_headlight_shadow_kernel), so at 2 a larger lamp changes little: try 12 with 3 or 4, or 20 with 4. Live.", rex::kDebugOnly, rex::Range{0.5, 50.0});

  REX_SETTING(i32, mcla_gpu_headlight_shadow_kernel, 2, "Diagnostic: how many texel fetches a side the headlight shadows' lookup makes: 2 (the default) reads 4 x 4 texels with 4 fetches and lets a penumbra grow to 1.5 texels each side (the first version's), "
    "3 reads 6 x 6 with 9 fetches (2.5 texels), 4 reads 8 x 8 with 16 fetches (3.5 texels). A larger footprint costs graphics card time (every pixel a headlight lights reads it) and shows a larger lamp "
    "(mcla_gpu_headlight_shadow_lamp_cm) as softer shadows. Live.", rex::kDebugOnly, rex::Range{2, 4});

  REX_SETTING(std::string, mcla_gpu_census_ps, "", "Diagnostic: up to 4 pixel shader identities, hex, comma separated. Per "
    "guest frame, the draws and vertices recorded with each; per report window, their "
    "distribution. Empty: off.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mcla_gpu_census_scale, false, "Diagnostic (render scale): logs once per case each resolve product a draw at "
    "another resolution scale reads (with the fetch's filters) and each copy of an image of the screen that lands "
    "away from its source. Off: nothing is checked.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mcla_gpu_census_targets, false, "Diagnostic: per report window, every pass the frames drew into (its EDRAM "
    "targets) with its draws per frame and the pixel shaders that drew there.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(std::string, mcla_gpu_class, "auto", "Debug: override the GPU class used for the preset recommendation and diagnostics. Auto uses the detected class. Live.", rex::Allowed("auto", "low", "mid", "high"), rex::kDebugOnly);

  REX_SETTING(std::string, mcla_gpu_rt_tier, "auto", "Debug: override the reported RT tier on a device that supports ray tracing. None exercises the unsupported-device path. Weak and strong use the same effect budgets. Auto uses the detected tier. Live.", rex::Allowed("auto", "none", "weak", "strong"), rex::kDebugOnly);

  REX_SETTING(std::string, mcla_gpu_rt_bench, "auto", "Diagnostic: the ray tracing benchmark that can move a card between the weak and the strong tier. "
    "auto: on the first start with a card that can trace (and again after its driver or the graphics API changes) a short compute pass "
    "traces a few million rays through a small synthetic city and logs the speed ('[gpu] rt bench: ...'), which is kept in "
    "rt_bench.txt next to larecomp.toml; off: no benchmark, and a kept result is not read; force: run it at every start. "
    "Takes effect at the next start.", rex::Allowed("auto", "off", "force"), rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(std::string, mcla_gpu_contact_shadows, "auto", "Retired setting: saved values have no effect. Live.", rex::Allowed("auto", "off", "high", "ultra"), rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_contact_blockers, 0, "Diagnostic: screen-space blockers: 0 off, 1 Bend, 2 previous march. Live.", rex::kDebugOnly, rex::Range{0, 2});
  REX_SETTING(f64, mcla_gpu_contact_bend_thickness, 0.005, "Diagnostic: assumed depth thickness of a contact shadow caster. Live.", rex::kDebugOnly, rex::Range{0.0001, 0.1});
  REX_SETTING(f64, mcla_gpu_contact_bend_threshold, 0.02, "Diagnostic: depth difference used to detect contact shadow edges. Live.", rex::kDebugOnly, rex::Range{0.001, 1.0});
  REX_SETTING(f64, mcla_gpu_contact_bend_contrast, 4.0, "Diagnostic: contact shadow contrast. Live.", rex::kDebugOnly, rex::Range{1.0, 16.0});
  REX_SETTING(bool, mcla_gpu_contact_bend_ignore_edges, true, "Diagnostic: omit detected depth edges from contact shadow casting. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_contact_bend_offset, false, "Diagnostic: offset contact shadow samples to the shared ray. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_contact_bend_precision, false, "Diagnostic: offset contact shadow samples for limited depth precision. Live.", rex::kDebugOnly);
  REX_SETTING(i32, mcla_gpu_contact_bend_view, 0, "Diagnostic: contact shadow view, 0 off, 1 depth edges, 2 wave index. Live.", rex::kDebugOnly, rex::Range{0, 2});

  REX_SETTING(i32, mcla_gpu_cabin_sun_shadow, 5, "Diagnostic: cockpit sun shadow. 0 keeps original visibility, 1 exempts the car from its own screen-space blockers, 2 exempts its shadow map, 3 exempts its car-only RT sun ray from its own body and tyres, 4 restores part of the combined sun loss, 5 exempts the car from its own contact shadow on all paths. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_contact_shadows_car_map_march, false, "Diagnostic: with the player's car's own sun shadow map in the frame (car_shadow_map.h), the short march that "
    "the car's own pixels (and any vehicle's) take also runs on the pixels the map covers, and the pixel gets the darker "
    "of the two. False: where the map holds a part of the car at a vehicle's pixel the map is the truth about the car's "
    "own parts (a wing's plate and its posts, a mirror, a sill), which the march only guesses from the picture's depth "
    "(a thin part has no thickness there), so that pixel takes no march steps and its contact shadow is the map's. "
    "For comparing the two on the wing and the mirrors (view 5 shows the map's term). Live.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_contact_shadows_car_sun, 1, "Diagnostic: where a car's pixel takes the sun's visibility from when the contact shadows work out the "
    "sun's share of its light. 1: from the game's own car sun image, the 256 m wide top-down image of the "
    "ground's sun visibility that every car shader reads for its colour (contact_trace.h), so a car in a "
    "building's shade gets no contact shadow of the sun's and a car half in it gets half; a frame without "
    "that image (6 h, 18 h, rain, night) takes 1. 0: always 1, which is a lit car's term wherever the car "
    "stands (the first fix for the comb under the R34's wing, for comparing). The game's screen sized mask "
    "is never used on a car: it is made before the cars are drawn and holds the world behind them. Live.", rex::kDebugOnly, rex::Range{0, 1});

  REX_SETTING(f64, mcla_gpu_contact_shadows_fade, 0.6, "Diagnostic: how much of the contact shadows' ray a shadow stays fully dark over, 0.2 to 0.98: "
    "past that share of the ray's length it fades out, so that a shadow cut off by the ray's end "
    "does not end in a hard line. At 0.2 it looks like the first version's fade (a quarter of the "
    "shadow gone half way along the ray). Live.", rex::kDebugOnly, rex::Range{0.2, 0.98});

  REX_SETTING(bool, mcla_gpu_contact_shadows_fast, true, "Diagnostic: the cheaper contact shadows, to compare against the plain ones (false: the passes as "
    "they were). The march takes fewer steps where its ray covers few pixels on the screen (far "
    "pixels, a smaller picture; the squared spacing is kept), and the 3x3 filter that keeps shadow "
    "edges is done inside the apply pass, which saves a pass and a full size image write (only where "
    "the contact passes run at the picture's size: ultra, or the occlusion on ultra). With that, and in a "
    "frame that has the game's sun shadow mask, the march is also left out where the game's own shadow "
    "covers a pixel and its neighbours (the apply cannot use the result there: exactly the same picture). "
    "The picture is the same to within a shadow edge moving by a pixel. Live.", rex::kDebugOnly);

  REX_SETTING(f64, mcla_gpu_contact_shadows_length, 0.6, "Diagnostic: how far toward the sun contact shadows look, in the game's world units (about "
    "metres), with the sun high. The length grows with a low sun (0.7 / tan of its elevation, 1 to 3 "
    "times). Live.", rex::kDebugOnly, rex::Range{0.1, 3.0});

  REX_SETTING(f64, mcla_gpu_contact_shadows_mask_gain, 2.0, "Diagnostic: what the game's sun shadow mask's stored value is multiplied by to give the sun's "
    "visibility (1 lit): the game's collector stores half of it and the lit shaders multiply by 2. "
    "Look at mcla_gpu_contact_shadows_view 3 (white where lit) if shadows are darkened twice or not "
    "at all. Live.", rex::kDebugOnly, rex::Range{0.5, 4.0});

  REX_SETTING(f64, mcla_gpu_contact_shadows_thickness, 0.3, "Diagnostic: how far in front of a step of the ray a surface may be and still hide it, in the "
    "game's world units: a thing nearer to the camera than that only overlaps on screen and hides "
    "nothing. Live.", rex::kDebugOnly, rex::Range{0.05, 3.0});

  REX_SETTING(i32, mcla_gpu_contact_shadows_view, 0, "Diagnostic: shows a stage of the contact shadows as a grey picture instead of applying them "
    "(only while they are on, and instead of mcla_gpu_ao_view): 1 the factor the picture is "
    "multiplied by (white: none), 2 the contact visibility (black where the ray is hidden), 3 the "
    "sun's visibility (the game's shadow mask: white lit; white everywhere where the frame has none), "
    "4 the sun's share of the light, 5 the player's car's own sun shadow map's term alone (white; black where "
    "the map shadows the pixel: the wing, the mirrors, the sills and the wheels on the car and on the road "
    "near it; white everywhere in a frame without the map: car_shadow_map.h), 6 the sun's visibility the share "
    "of the light took (the game's mask on the world, the game's car sun image on a car, 1 on a car in a frame "
    "without that image), 7 the ray traced sun ray's term alone (white; black where the ray from the pixel toward the sun "
    "meets the player's car: its own parts on it, and its shadow on the road; white everywhere in a frame without it: "
    "car_rt_ao.h). Raw contact captures: 8 map u, 9 v, 10 receiver depth, 11 stored depth, 12 bias in metres, 13 sun facing, "
    "14 car ray visibility (set mcla_gpu_rt_denoise_v2=false for raw rays), 15 under-car probe tags (no vehicle: black; marked player caster excluded: dark; missing player mark or untagged vehicle caster: bright, with a small added value for probes that contribute). -1 means unavailable. 0: off. Live.", rex::kDebugOnly, rex::Range{0, 15});

  REX_SETTING(i32, mcla_gpu_contact_skip_stat, 0, "Diagnostic: with mcla_gpu_contact_shadows_fast and the game's sun shadow mask in the frame, every N frames (0: never) the contact march's "
    "skip is counted: a second march pass classifies every pixel (skipped under the game's own shadow, the sky or past the fade, turned from "
    "the sun, marching) with the mask's stored value at its centre, and the log gets the shares, the spread of those values (does the "
    "game's shade store exactly 0, which the skip needs?) and the model's march time for that share. That frame costs one more march and a "
    "readback of the picture. Live.", rex::kDebugOnly, rex::Range{0, 100000});

  REX_SETTING(bool, mcla_gpu_coverage_queries, false, "With mcla_gpu_edram_aliasing: an occlusion query around each opaque draw the detector "
    "takes to cover its scissor, checking that it did. Costs GPU time, for "
    "checking a report. Off: no query pool is made, read or reset, and such takes go "
    "unchecked (listed once per pair).", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mcla_gpu_debug_layer, false, "Enable the D3D12 debug layer before the device exists and log its warnings "
                    "and errors. Needs D3D12SDKLayers.dll from the same Agility SDK release as "
                    "D3D12\\D3D12Core.dll, placed next to it (the system's copy belongs to the OS "
                    "runtime). Vulkan validation is a property of a Debug build of Plume and "
                    "cannot be switched on here.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mcla_gpu_d3d12_chain_hook, false, "Create the ordinary D3D12 swap chain through the caller's creation hook. Requires a restart.",
              rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(i32, mcla_gpu_dlss_mask_tags, 7, "Diagnostic: which of Streamline's hint inputs carry the masks DLSS is given (what is drawn "
    "again for the upscaler: shadows of cars, particles, light volumes, car glass). Add up: 1 the "
    "reactive mask goes in as the bias-current-colour hint, 2 as the reactive mask hint, 4 the glass "
    "mask goes in as the transparency and composition hint. 7: all three. Used with "
    "mcla_gpu_upscaler_mask_test (an all-ones mask) to see which hint the DLSS plugin reads: with "
    "the test on, 1 alone, then 2 alone, then 4 alone; the one that makes the picture lose its "
    "smoothness over time is read. Live.", rex::Range{0, 7}, rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_vendor_denoiser, true, "The pause menu's DLSS RAY RECONSTRUCTION row (a GeForce RTX card) or AMD FSR RAY REGENERATION row (a Radeon RX 9000 series card on Windows 11): "
    "the graphics card maker's denoiser, who cleans the grain out of the noisy effects (the reflections on surfaces, the ray traced reflections, the ray traced bounce light). Other cards have no such row and use our own denoisers. "
    "Off uses LARecomp's denoisers. Without a saved choice, DLSS Ray Reconstruction defaults on only on an RTX 40 series card or newer, with DLSS upscaling, the required files and an active ray traced effect it supports; it takes a lot of time on RTX 20 and 30 series cards. "
    "AMD FSR Ray Regeneration defaults on when the card and installed files support it on Direct3D 12. It works with any upscaler. "
    "A switch is live and the frames in between are the upscaler's own; only DLSS Ray Reconstruction's plugin is loaded when the game starts, so turning it on in a game that started with it off asks for a restart. "
    "Live.");

  REX_SETTING(std::string, mcla_gpu_denoiser, "row", "Debug denoiser comparison. row follows the vendor preference, auto uses the vendor auto policy, rr prefers the vendor where eligible, ours uses the built-in filters, and nrd asks for NRD with a built-in fallback. "
    "Use a bare value for every effect or effect:value for one effect. A bare nrd switches the vendor plan off. A scoped choice uses the vendor support available in the frame. "
    "Live. A value in the settings file is not an override. Legacy saved values migrate to the player toggle.", rex::kDebugOnly,
    rex::Allowed("row", "auto", "rr", "ours", "nrd",
      "bounce:auto", "bounce:rr", "bounce:ours", "bounce:nrd",
      "city-reflections:auto", "city-reflections:rr", "city-reflections:ours", "city-reflections:nrd",
      "world-ao:auto", "world-ao:rr", "world-ao:ours", "world-ao:nrd",
      "city-sun:auto", "city-sun:rr", "city-sun:ours", "city-sun:nrd",
      "local-shadows:auto", "local-shadows:rr", "local-shadows:ours", "local-shadows:nrd",
      "car-reflections:auto", "car-reflections:rr", "car-reflections:ours", "car-reflections:nrd",
      "car-ao:auto", "car-ao:rr", "car-ao:ours", "car-ao:nrd",
      "car-sun:auto", "car-sun:rr", "car-sun:ours", "car-sun:nrd"));

  REX_SETTING(std::string, mcla_gpu_dlss_rr, "auto", "Debug (A/B): overrides the DLSS RAY RECONSTRUCTION row (mcla_gpu_vendor_denoiser, and the debug chooser mcla_gpu_denoiser) for NVIDIA DLSS Ray Reconstruction (RR), a denoiser and upscaler in one that replaces DLSS "
    "Super Resolution where our effects leave noise it can clean. auto (the default): the row decides. off: nothing of it exists whatever the row says: the plugin is not asked for and nothing changes. probe: Streamline is started with the RR plugin (an RTX "
    "card, sl.dlss_d.dll and nvngx_dlssd.dll next to the exe) and the log says whether this card and driver support it and which sizes it takes, but no frame uses it. on: RR is chosen as the row turned on would choose it, "
    "and without the row's rule that an effect it can clean is on (RR over a frame with nothing to denoise, for the A/B and cost runs), which the log says each time the choice changes and why not. While it is chosen, Ray Reconstruction's context is made in the background beside Super Resolution's, which keeps upscaling the frames meanwhile and every frame "
    "Ray Reconstruction cannot take (the pause, garage and map worlds, cutscenes, frames without guides); the switch between them is live and never restarts. Read at the start (Streamline's plugins are chosen when "
    "it starts; on Vulkan only when DLSS is the saved upscaler).", rex::kDebugOnly, rex::kRequiresRestart, rex::Allowed("auto", "off", "probe", "on"));

  REX_SETTING(std::string, mcla_gpu_ray_regen, "auto", "Debug (AMD FSR Ray Regeneration): whether AMD's denoiser runtime is opened and asked at the start. auto (the default): only when an effect that can hand it a signal exists (the screen-space reflections do, and the AMD FSR RAY REGENERATION row is on: nothing is opened while it is off, and a row that is turned on opens it live). off: never. probe: on a Radeon RX 9000 series card on Direct3D 12 (never on any other PC) amd_fidelityfx_loader_dx12.dll and amd_fidelityfx_denoiser_dx12.dll are opened on a worker thread, the runtime's providers are listed and a small trial context is made: the log's '[gpu] ray regen:' lines say whether this card and driver take it and what a context costs, and no frame uses it. on: the AMD FSR RAY REGENERATION row on, with the rule that an effect it can clean is on lifted (the A/B and cost runs). Read at the start.", rex::kDebugOnly, rex::kRequiresRestart, rex::Allowed("auto", "off", "probe", "on"));

  REX_SETTING(i32, mcla_gpu_ray_regen_ssr, 1, "Debug (A/B, AMD FSR Ray Regeneration): what the screen-space reflections do while AMD FSR Ray Regeneration takes the frame. 1 (the default): the trace is the signal it denoises (radiance at the trace's half size with the ray's hit distance, next to guides in AMD's formats) and the reflections' resolve reads its output, with no accumulation over frames of their own. 0: they keep their own accumulation even then (the picture to compare with). With AMD FSR Ray Regeneration not the choice (every PC but a Radeon RX 9000 series card on Direct3D 12 with the AMD FSR RAY REGENERATION row on) nothing changes, whatever this says. Live.",
    rex::kDebugOnly, rex::Range{0, 1});

  REX_SETTING(i32, mcla_gpu_dlss_rr_view, 0, "Debug (Ray Reconstruction guides): draws one of the images the DLSS Ray Reconstruction guide pass makes from the G-buffer over the upscaler's output "
    ": 1 the diffuse albedo, 2 the normal (0.5 + 0.5 n), 3 the roughness, 4 the specular albedo, 5 the hit distance (black on a "
    "surface, blue in the sky), 6 the responsivity. The guide pass runs while mcla_gpu_dlss_rr is on (DLSS, an RTX card that supports Ray Reconstruction) "
    "or, for a view, whenever an upscaler runs; the G-buffer planes it reads are made from the frame after it is asked for. The game's tone map and UI are "
    "drawn over the view as usual. A frame with no G-buffer (the pause menu, the garage, the map, a cutscene) shows the upscaler's own picture. 0: off. "
    "Live.",
    rex::kDebugOnly, rex::Range{0, 6});

  REX_SETTING(i32, mcla_gpu_dlss_rr_test, 0, "Debug (Ray Reconstruction fallbacks): makes the frames Ray Reconstruction cannot take happen on purpose, to see that Super Resolution takes them and the switch back needs no rebuild of the context. "
    "0: off. 1: the guide images are withheld from the upscaler for 30 frames in every 60 (the frames are Super Resolution's, the plan says the guides are missing, the context stays). "
    "2: in the same frames the dispatch carries no diffuse albedo, so the rules refuse the guides and Super Resolution takes the frame in the same call (the census counts them). "
    "3: Ray Reconstruction's evaluation fails three frames in a row, once: it is dropped for the session and Super Resolution goes on (the log says so; DLSS stays on). "
    "Only while Ray Reconstruction is the plan (mcla_gpu_dlss_rr on). Live.",
    rex::kDebugOnly, rex::Range{0, 3});

  REX_SETTING(i32, mcla_gpu_dlss_rr_ssr, 0, "Debug (A/B, Ray Reconstruction): what the screen-space reflections do while Ray Reconstruction takes the frame. "
    "0 (the default): they keep their own accumulation even then. 1: they hand it their raw one-ray-a-pixel result straight into the colour (no accumulation over frames of their own: Ray Reconstruction is the denoiser) and write how far each ray went into "
    "its hit distance guide (the picture to compare with: a wet road's reflection broke into blocks and coloured dots this way while the camera moved). With Ray Reconstruction not the plan (Super Resolution, FSR, no upscaler) nothing changes, "
    "whatever this says. Live.",
    rex::kDebugOnly, rex::Range{0, 1});

  REX_SETTING(i32, mcla_gpu_dlss_rr_car_refl, 1, "Debug (A/B, Ray Reconstruction): what the ray traced reflections of the cars do while Ray Reconstruction takes the frame. "
    "1 (the default): the paint reads the trace's raw image (the filter that takes the cone's grain out, mcla_gpu_car_selfrefl_rt_denoise, is skipped: Ray Reconstruction is the denoiser) and the distance of "
    "each reflection's hits is written into its hit distance guide. 0: the filter runs even then (the picture to compare with). With Ray Reconstruction not the plan nothing changes, whatever "
    "this says. Live.",
    rex::kDebugOnly, rex::Range{0, 1});

  REX_SETTING(i32, mcla_gpu_dlss_rr_rt_gi, 1, "Debug (A/B, Ray Reconstruction): what the ray traced bounce light's per-pixel pass (ULTRA on a strong ray tracing card) does while Ray Reconstruction takes the frame. "
    "1 (the default): it hands Ray Reconstruction its raw one-ray-a-pixel diffuse light (no filter of its own: Ray Reconstruction is the denoiser) and the length of each ray as the hit distance guide where no reflection gave one. "
    "2: the same, but without the hit distance (NVIDIA's guide asks for it of the specular only). 0: it keeps its own filter even then (the picture to compare with). With Ray Reconstruction not the plan "
    "(Super Resolution, FSR, no upscaler) nothing changes, whatever this says. Live.",
    rex::kDebugOnly, rex::Range{0, 2});

  REX_SETTING(i32, mcla_gpu_dlss_rr_rt_lights, 1, "Debug (A/B, Ray Reconstruction): what the ray traced light visibility (mcla_gpu_rt_lights) does while Ray Reconstruction takes the frame. 1 (the default): the filter "
    "does not run (Ray Reconstruction is the denoiser: it cleans the picture the light pass draws with the one-ray-a-pixel visibility in it), and the light pass reads the unfiltered visibility. 0: the effect keeps its own filter even then (the picture to compare with). "
    "With Ray Reconstruction not the plan (Super Resolution, FSR, no upscaler) nothing changes, whatever this says. Live.",
    rex::kDebugOnly, rex::Range{0, 1});

  REX_SETTING(i32, mcla_gpu_dlss_rr_rt_ao, 1, "Debug: use raw ray traced ambient occlusion while DLSS Ray Reconstruction takes the frame. 0 keeps the built-in denoiser. Live.", rex::kDebugOnly, rex::Range{0, 1});

  REX_SETTING(std::string, mcla_gpu_dlss_mode, "dlaa", "DLSS's mode, NVIDIA's names and the share of the output the scene is drawn at: dlaa (100%, "
    "only smoothed), quality (67%), balanced (58%), performance (50%) or ultra_performance (33%), "
    "per direction, of the output (the window's 16:9 area, whatever mcla_gpu_resolution_scale "
    "says). Live: the scene is drawn at the new size from a frame boundary once the upscaler is "
    "ready for it (several seconds for DLSS), and the old mode works until then.");

  REX_SETTING(bool, mcla_gpu_edram_aliasing, false, "EDRAM inheritance detector: per EDRAM tile and aspect, the identity that wrote it "
    "last, reporting a draw or a resolve that would see another identity's bytes on the console -- which the host "
    "does not carry over. Off: none of its work is done.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(u32, mcla_gpu_edram_capture, 0, "With mcla_gpu_edram_aliasing: a RenderDoc capture of the frame after the first report of "
    "each kind picked by these bits, 4 at most: 1 a pair met by a write that keeps "
    "or blends another identity's bytes, 2 a pair met by a read, 4 the first reader of "
    "inherited bytes of each kind. 0: none. Needs the game started under RenderDoc.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(std::string, mcla_gpu_env_resolution, "on", "Sharper reflections in car paint, windows and trim. On draws a "
    "1024x512 environment map. Off uses the game's 512x256 map. Live.",
    rex::Allowed("on", "off", "auto", "game", "high", "ultra"));

  REX_SETTING(bool, mcla_gpu_env_fallback, true,
    "Use the environment map where screen reflections have no usable result. Turn off for comparison. Live.",
    rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_env_hold, true, "Reuse the car environment map until the view or lighting changes. "
    "Turn off to draw it every frame for comparison. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_hud_map_hold, true, "Refresh the HUD radar at 30 Hz or sooner when the map changes. "
    "Turn off to draw it every frame for comparison. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_flicker_probe, false, "Diagnostic: read every guest frame back, as the window shows it, and log "
    "the blocks of 16x16 pixels that change for 1-5 frames and come back to exactly their "
    "old bytes (a flicker). Meant for a static scene such as the pause menu. Costs a copy of "
    "the image per frame on the GPU and about a millisecond of render-thread CPU. Off: "
    "nothing is made.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(u32, mcla_gpu_flicker_probe_dumps, 12, "With mcla_gpu_flicker_probe: how many flicker events also write the frame before, the "
    "first frame of the blip and the frame after as mcla_flicker_<event>_<frame>_<what>.tga "
    "next to the executable (3.7 MB each at 1280x720).", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(std::string, mcla_gpu_flicker_probe_shots, "", "With mcla_gpu_flicker_probe: a comma-separated list of guest frame numbers, each written "
    "as mcla_flicker_000_<frame>_shot.tga next to the executable whether or not it flickered. "
    "For comparing what two platforms or builds put in the window at the same frame.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(std::string, mcla_gpu_frame_generation, "off", "Frame generation: off, fsr31 (AMD FSR 3.1 frame generation, on any graphics card, with or "
    "without an upscaler), metalfx (MetalFX frame interpolation on macOS), or dlss (NVIDIA DLSS frame generation through Streamline, on an RTX 40 or "
    "50 series card: 2x, and 3x or 4x on an RTX 50 with mcla_gpu_frame_generation_multiplier; "
    "Streamline presents the frames, and on Vulkan it applies from the next start). An interpolated "
    "frame is made between every two the game renders and "
    "shown half a frame before the real one, so a game that renders 60 frames a second shows 120. "
    "It does not make the game react faster: the real frames are shown one frame later and the "
    "latency reducer (NVIDIA Reflex, AMD Anti-Lag 2) is switched on while it runs, where the card "
    "has one. Only the 3D scene is generated; the menus, the pause menu, the map and the loading "
    "screens are shown as the game draws them, and the interface is drawn over each generated "
    "frame. The frame rate limit counts rendered frames while it runs "
    "(mcla_gpu_frame_generation_fps_limit). Wants a display of 100 Hz or more or a variable refresh "
    "display. Live: it is taken at a frame boundary and the picture may flicker once while the "
    "window's swap chain is made again. Only offered where the graphics card and the selected "
    "provider can run it.");

  REX_SETTING(i32, mcla_gpu_frame_generation_fps_limit, -1, "The frame rate cap while frame generation runs, in frames the game RENDERS a second (twice as "
    "many are shown): -1 is HALF DISPLAY, the default, the floor of 97% of half of the display's "
    "refresh rate (116 at 240 Hz, 58 at 120 Hz), which fills the display; it is only offered on a "
    "display of 100 Hz or more, and where it is not the cap you chose (fps_limit) applies. 0 is no "
    "cap, and a number from 1 to 360 caps the rendered frames at it (60 shows 120). A cap above half "
    "the display's rate adds latency: the frames queue in front of the display. Live.", rex::Range{-1, 360});

  REX_SETTING(i32, mcla_gpu_frame_generation_multiplier, 2, "How many frames DLSS frame generation shows for each one the game renders (mcla_gpu_frame_"
    "generation = dlss): 2 makes one in between, 3 two, 4 three. 3 and 4 need an RTX 50 series card "
    "(the plugin says how many the card takes; a higher number than it takes is lowered). The frame "
    "cap counts rendered frames (mcla_gpu_frame_generation_fps_limit). Live.", rex::Range{2, 4});

  REX_SETTING(bool, mcla_gpu_frame_generation_early_copy, true, "Vulkan on a card with one graphics queue (RADV, the Steam Deck and other AMD cards on Linux): "
    "frame generation copies both pictures to the screen's images as soon as they are handed over, ahead of the next frame's drawing. "
    "Off copies each after its frame is done, which then waits behind the next frame: for comparing. Read when frame generation switches on.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_frame_generation_shared_queue, false, "Vulkan: frame generation presents on the render queue's own native queue, as a card with one graphics queue does. "
    "For testing that case on a card that has two. Read when frame generation switches on.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_frame_generation_tearing, false, "Frame generation presents with vertical sync (FIFO), so a frame is never torn and a variable "
    "refresh display follows the frames. On presents immediately instead, which tears. Live: read at "
    "every present while frame generation runs.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_fsr, false, "FSR1 on the present: when the window's letterbox is larger than the front buffer on both "
    "axes, EASU passes (at most 2x per axis each) up to it, then RCAS. Otherwise the bilinear present. Live.");

  REX_SETTING(std::string, mcla_gpu_fsr31_mode, "native_aa", "FSR 3.1's mode, AMD's names and the share of the output the scene is drawn at: native_aa "
    "(100%, only smoothed), quality (67%), balanced (59%), performance (50%) or ultra_performance "
    "(33%), per direction, of the output (the window's 16:9 area, whatever "
    "mcla_gpu_resolution_scale says). Live: the scene is drawn at the new size from a frame "
    "boundary once the upscaler is ready for it, and the old mode works until then.");

  REX_SETTING(std::string, mcla_gpu_fsr4_mode, "native_aa", "FSR 4's mode, AMD's names and the share of the output the scene is drawn at: native_aa "
    "(100%, only smoothed), quality (67%), balanced (59%), performance (50%) or ultra_performance "
    "(33%), per direction, of the output (the window's 16:9 area, whatever "
    "mcla_gpu_resolution_scale says). Live: the scene is drawn at the new size from a frame "
    "boundary once the upscaler is ready for it, and the old mode works until then.");

  REX_SETTING(bool, mcla_gpu_fsr_debug_view, false, "Test lever (FSR 3.1 and FSR 4 only): the upscaler's context is made with AMD's debug "
    "visualization (it holds more video memory) and every dispatch asks it to draw its own views "
    "into the picture it makes: the motion vectors it received and how much it trusts its history "
    "(its reactive, disocclusion and blend factor views, as its version has them; in FSR 4 the "
    "bright purple is a pixel whose history it does not trust). Everything the game does "
    "afterwards (bloom, tone map) reads that picture, overlay included. A change makes a new "
    "context: about half a second of plain frames. For A/B. Live.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_fsr_max_passes, 4, "Most FSR1 EASU passes (each at most 2x per axis); a bilinear stretch finishes what they "
    "leave. The SDK presenter's present_fsr_max_upsampling_passes. Live.", rex::kDebugOnly, rex::Range{1, 4});

  REX_SETTING(f64, mcla_gpu_fsr_min_disocclusion_accumulation, -1.0, "Test lever (FSR 3.1): FSR's fMinDisocclusionAccumulation (its default is -0.333; only 0 to 1 "
    "can be set here). AMD: raising it may reduce the white flicker of thin objects that "
    "disocclude one another often; too high, ghosting. -1: not set, FSR's own default. Passed to the "
    "context once it exists and again when it changes. For A/B. Live.", rex::kDebugOnly, rex::Range{-1.0, 1.0});

  REX_SETTING(std::string, mcla_gpu_fsr_preset, "custom", "With mcla_gpu_fsr on: the internal resolution scale is the screen's (the window's 16:9 "
    "area over the game's 1280x720, followed while the game runs) divided by an FSR1 quality "
    "ratio -- ultra_quality 1.3, quality 1.5, balanced 1.7, performance 2, ultra_performance 3 -- "
    "on the 0.05 grid and at least 0.5, and FSR1 upscales it to the window. custom: "
    "mcla_gpu_resolution_scale (by default the screen's, which leaves FSR1 nothing to upscale: pick "
    "a preset). With mcla_gpu_fsr off it is not used, nor while a temporal upscaler "
    "(mcla_gpu_upscaler) runs. Live, like mcla_gpu_resolution_scale.");

  REX_SETTING(f64, mcla_gpu_fsr_shading_change_scale, 0.0, "FSR 3.1's fShadingChangeScale, 0 and up (FSR's own default is 1). More makes its computed "
    "shading change count for more, so a pixel whose lighting changed lets go of its history "
    "faster; 0, the default here, turns that off (together with the velocity factor of 0, the "
    "strongest flickers of a still scene drop by about two thirds). -1: not set, FSR's own default "
    "is restored. Passed to the context once it exists and again when it changes. Debug only. Live.", rex::kDebugOnly, rex::Range{-1.0, 16.0});

  REX_SETTING(f64, mcla_gpu_fsr_sharpness, 0.2, "FSR1 RCAS sharpness reduction in stops: 0 sharpest, 2 softest (the SDK presenter's "
    "present_fsr_sharpness_reduction and its default). Live.", rex::Range{0.0, 2.0});

  // FSR's own tuning constants, passed through ffxConfigure on the context (FfxApiConfigureUpscaleKey;
  // debug only, live, never saved). -1 is "not set": FSR's own default. A value of 0 or more is passed to
  // the context before its first dispatch and again whenever it changes; the runtime clamps it to its
  // range. FSR 3.1 reads them; FSR 4's provider may refuse the keys (the log says what it answered).
  // The first two are 0 by default (the play build's values: measured on a still scene, the strongest
  // flickers drop by about two thirds, and no ghosting shows while driving); the third is a test lever
  // with FSR's own default.
  REX_SETTING(f64, mcla_gpu_fsr_velocity_factor, 0.0, "FSR's fVelocityFactor, 0 to 1 (FSR's own default is 1). 0, the default here, trusts the history "
    "less where something moved, which steadies bright pixels (on a still scene the strongest "
    "flickers drop by about two thirds, with no visible ghosting while driving). -1: not set, FSR's "
    "own default is restored. Passed to the context once it exists and again when it changes. Debug "
    "only. Live.", rex::kDebugOnly, rex::Range{-1.0, 1.0});

  REX_SETTING(std::string, mcla_gpu_gbuffer, "auto", "Diagnostic (G-buffer): which planes of the G-buffer the main view's lit shaders write beside the "
    "game's colour. off: none, and the game's own shaders draw, bit for bit. normals: the world normal of the surfaces whose shader has the G-buffer variant, "
    "into a second render target the main view's draws carry, cleared with the game's own clear of the main colour. full: the same, the other planes are not "
    "written yet. auto: what the effects that are on ask for (the contact shadows ask for the normal while they are on, the ambient occlusion and the bounce light while mcla_gpu_ao_gbuffer_normals is on; none asking: no image is made and no shader changes). The colour of the picture "
    "is the same with it on. Not in the 4x views behind the pause menu and the map, nor in a cutscene. Live (the first frame with it on builds the extra shaders "
    "and pipelines: a short stutter).", rex::kDebugOnly, rex::Allowed("auto", "off", "normals", "full"));

  REX_SETTING(std::string, mcla_gpu_gbuffer_attach, "auto", "Diagnostic (G-buffer): which draws of the main view bind the G-buffer's render targets. writers: only the draws whose shader "
    "writes it (the planes keep what an earlier draw wrote under a draw of a shader that has no variant yet). all: every draw of the main view's window, the ones that "
    "write no plane with a blend state that clears (an opaque draw: the pixels become no data) or masks (a blended draw: they stay); no render pass switch, no stale "
    "pixels. It needs a blend state per render target: Vulkan has it, Direct3D 12 only with the Plume fix that enables independent blending, and forcing all without "
    "it puts undefined values in the planes. auto: all where the back end has it, writers where not. Live.", rex::kDebugOnly, rex::Allowed("auto", "writers", "all"));

  REX_SETTING(i32, mcla_gpu_gbuffer_view, 0, "Diagnostic (G-buffer): draws one plane of the G-buffer over the main view at the mid-scene depth copy, where the ambient "
    "occlusion runs (only while mcla_gpu_gbuffer makes the plane): 1 the normal as a colour (0.5 + 0.5 n), 2 the albedo, 3 the smoothness, 4 the class "
    "of each pixel as a colour, 5 which pixels hold data (white) and which do not (black), 6 the lit weight, 7 the missing pixels (green: data; red: the depth "
    "holds geometry and the planes hold no data; black: the sky), 8 the metals (white: the class chrome or metal, or the metal flag), 9 the roughness (1 - the smoothness) as a grey. The planes no shader writes yet show as no data. The rest of the frame (particles, tone map, "
    "glow) is drawn over it as usual, so the colours are the game's after the tone map. 0: off. Live.",
    rex::kDebugOnly, rex::Range{0, 9});

  REX_SETTING(i32, mcla_gpu_gbuffer_texture_rows, 1, "Diagnostic (G-buffer, PBR level 2): which per-texture material rows change what the G-buffer's draws carry. 1: the compiled-in table (our "
    "classification of the game's textures, tools/gbuffer_materials), then the files (the generated table beside the shader pack, the mods folder's "
    "gbuffer_texture_materials.txt, MCLA_GBUFFER_TEXTURE_MATERIALS). 0: no row at all, every draw has its shader family's own material (the A/B switch, and "
    "what a census run sees). 2: the compiled-in table only. 3: the files only. Live: the next frame reads the rows again.",
    rex::kDebugOnly, rex::Range{0, 3});

  REX_SETTING(bool, mcla_gpu_screen_extract, true, "Diagnostic (shared screen products): where the depth chain, the normal image and the bounce light's colour chain are recorded. true (the default): by the shared screen "
    "products, once a frame, into images they own (the ambient occlusion, the bounce light, the contact shadows and the reflections read them). false: by the ambient "
    "occlusion's own passes into the same images (the old path, kept for one release to compare pictures). Both give the same bits. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_screen_hiz_fused, true, "Diagnostic (shared screen products): how the Hi-Z's first levels are made while the reflections want it. true (the default): the depth chain's own passes write them beside their "
    "images in the same draw (the depth pass the Hi-Z's level 0, the two coarser depth levels its levels 1 and 2), so that the Hi-Z's own passes for them are not recorded. false: "
    "the Hi-Z's own pass for every level (the old path, kept for one release to compare pictures). Both give the same bits. Needs mcla_gpu_screen_extract. Live.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_screen_view, 0, "Diagnostic (shared screen products): draws one product of the shared screen frame over the main view at the mid-scene depth copy, where the ambient "
    "occlusion runs (it runs a frame of its own for this when it and the contact shadows are off): 1 the linear depth, 2 the Hi-Z level mcla_gpu_screen_view_level (the min of "
    "the linear depth, each texel stretched over the pixels it covers), 3 the Hi-Z level against the pixels it covers (red where it is deeper than one of them, which cannot "
    "be; green, brighter where the min is nearer than the pixel), 4 the normal image (only in a frame whose passes make it), 5 the vehicle mark of the depth, 6 colour_post (the level mcla_gpu_screen_view_level; only while a consumer or this view makes it), 7 the history's colour (the last frame's colour_post). The rest of the "
    "frame (particles, tone map, glow) is drawn over it as usual. 0: off. Live.", rex::kDebugOnly, rex::Range{0, 7});

  REX_SETTING(i32, mcla_gpu_screen_view_level, 0, "Diagnostic (shared screen products): the level the views 2 and 3 (the Hi-Z) and 6 (colour_post) of mcla_gpu_screen_view show: 0 is the traced size (colour_post's own size for the view 6), "
    "each level above is half the one below (the Hi-Z has 7 levels at 1080 lines, down to 1/64, colour_post up to 5 and only while the reflections want them); a level the chain does not have shows its last. Live.", rex::kDebugOnly, rex::Range{0, 7});

  REX_SETTING(std::string, mcla_gpu_ssr, "auto", "Adds reflections of visible cars and lights to wet roads and glossy surfaces. High and Ultra change sampling quality. Off keeps the game's reflections. Live.", rex::Allowed("auto", "off", "high", "ultra"));

  REX_SETTING(i32, mcla_gpu_ssr_view, 0, "Diagnostic (screen-space reflections): draws one picture over the main view in place of the effect's add, where the ambient occlusion runs: 1 the term the effect adds (alone on black), 2 the class gate "
    "(green a pixel that reflects, brighter with its share; blue the stub's; orange a vehicle or the paint and chrome, which keep their own reflections; dark red anything else; black no data), 3 the raw trace at "
    "half size before the accumulation (premultiplied radiance), 4 the trace's distance (blue to white by a log scale, orange where the hit is a vehicle's, red a ray that found nothing, black not traced), 5 the game's road reflection view as the effect reads it, over the whole picture (black: none in this frame), 6 the term's sign (green what is added, red what is taken out of the game's own reflection). 0: off. Live.", rex::kDebugOnly, rex::Range{0, 6});

  REX_SETTING(std::string, mcla_gpu_rt_gi, "off", "Traces bounced light from city geometry. Needs ray queries and the city data. Live.", rex::Allowed("auto", "off", "high", "ultra"));

  REX_SETTING(i32, mcla_gpu_rt_gi_view, 0, "Diagnostic (ray traced bounce light, the probe field's apply): draws one picture over the main view in place of the bounce light's add, at the trigger where the field runs: 1 the irradiance the field holds at the pixel, 2 the confidence (red the field has nothing there, green it stands), 3 the sky visibility (dark blue closed, white open), 5 the ground baseline the field's irradiance is reduced by, 6 the leak test (green no probe is hidden from the point by geometry, red all of them are), 9 the light the pass adds (alone on black, four times as bright), 10 the net irradiance after the baseline, dead band, daylight correction and lookup confidence, 11 the occlusion's term the bounce is multiplied by. 4, 7 and 8 are the field's own pictures (the probes as spheres). 0: off. Live.", rex::kDebugOnly, rex::Range{0, 11});

  REX_SETTING(f64, mcla_gpu_rt_gi_daylight_recovery, -1.0, "Diagnostic: adjusts ray traced bounce where the probe field sees less sky than open ground. -1 uses the old apply, 0 enables the scene-colour gain, and positive values also recover that fraction of irradiance removed by the ground baseline. Live.", rex::kDebugOnly, rex::Range{-1.0, 0.125});
  REX_SETTING(f64, mcla_gpu_rt_gi_bounces, 0.5, "Diagnostic (ray traced bounce light): how much of the field's own light the probes take back in when they are updated, which is the second bounce and the ones after it for free: "
    "0 is strictly one bounce, 0.5 (the default) is about two, with brighter canyons; 0.95 at most, so that the loop cannot grow. Live.", rex::kDebugOnly, rex::Range{0.0, 0.95});

  REX_SETTING(bool, mcla_gpu_rt_gi_reuse_coarse_probes, true, "Debug: refresh half as many already populated coarse RT bounce probes after warm-up. New and stale probes keep priority. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_rt_gi_field_schedule, true, "Reuse settled distant RT bounce probes between scheduled refreshes.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_rt_gi_short_refresh_rays, true, "Debug: Use fewer rays to refresh established RT bounce probes. Keep full coverage during warm-up and streaming. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_rt_gi_quarter_lookup, true, "Debug: Sample the RT bounce field at quarter size in exterior 4K views and use the full field lookup at unsupported edges. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_rt_gi_fast_lookup_apply, true, "Debug: Use the dominant RT bounce probe where it accounts for almost all the light and reuse matching upsample guides. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_rt_gi_dry_run, false, "Diagnostic (ray traced bounce light): lets the probe field run in builds without the probe update, for testing frame order and resource setup. "
    "With RT BOUNCE LIGHT on, the field's textures are made, its reset and weights passes run and the apply is told of it, but nothing traces into the probes, so the field never becomes ready, shows nothing, "
    "and the screen-space bounce light stays the source. The RT BOUNCE LIGHT row is grey with (NOT READY) while the update is missing; this makes it live for a test. Has no effect once the update is built. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_gi_cabin, true, "Diagnostic (ray traced bounce light in the player's cabin): on (the default) the probe field's bounce light on the cabin's own surfaces (the driver, the dash, the wheel, the seats: a vehicle's part that is not paint, chrome or glass, inside the car's box) "
    "is cut to 30% while the camera is inside a roofed car, because the probes trace the city only and cannot see the car's roof (the glass's share is left); off is the field's light as it was (the street's irradiance at the cabin, as if the car had no roof). Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_gi_cabin_rig, false, "Debug: restrict the RT GI cabin shield to the rendered cockpit rig. Live.", rex::kDebugOnly);

  REX_SETTING(f64, mcla_gpu_ssr_strength, 1.0, "Diagnostic (screen-space reflections): the effect's strength, 0 to 4: the added reflection is multiplied by it (the class's own gain, the Fresnel term and the picture's edge fades come on top). Live.", rex::kDebugOnly, rex::Range{0.0, 4.0});

  REX_SETTING(f64, mcla_gpu_ssr_min_smooth, -1.0, "Diagnostic (screen-space reflections): a pixel rougher than this (0 rough to 1 mirror; the G-buffer's smoothness after the road's wetness raised it) is not reflected. -1: the default, 0.40 (a dry road at 0.30 is not, "
    "a wet one at 0.92 is). Live.", rex::kDebugOnly, rex::Range{-1.0, 1.0});

  REX_SETTING(i32, mcla_gpu_ssr_stub, 0, "Diagnostic (screen-space reflections): 0 uses the G-buffer's material plane (RT3) where the frame has it and the stub where it does not (every pixel whose world normal points up and is no vehicle is a road of "
    "smoothness 0.85); 1 always the stub. Live.", rex::kDebugOnly, rex::Range{0, 1});

  REX_SETTING(f64, mcla_gpu_ssr_wet, -1.0, "Diagnostic (screen-space reflections): the road's wetness, 0 dry to 1 pouring rain: it raises a road's and a sidewalk's smoothness. -1: what the game says (the vertex constant c43.x of the main view's draws, "
    "0.095 dry and 1.17 in rain, smoothed over about a second). A value forces it, to look at the wet road without rain. Live.", rex::kDebugOnly, rex::Range{-1.0, 1.0});

  REX_SETTING(f64, mcla_gpu_ssr_history, -1.0, "Diagnostic (screen-space reflections): the share of the last frames the accumulation keeps, 0 to 0.98 (0.9 is a mean of about ten frames; 0 draws the raw ray, noise and all). -1: the level's (high 0.90, ultra 0.92). "
    "Live.", rex::kDebugOnly, rex::Range{0.0, 0.98});

  REX_SETTING(f64, mcla_gpu_ssr_fallback, 1.0, "Diagnostic (screen-space reflections): the share of the game's own road reflection (its 256 x 256 planar view of the whole screen) the effect takes out of a road where its rays find a reflection of their own, 0 to 1 (times the strength the game shows that view with, VS c43.y): 1 replaces the soft reflection with the sharp one, 0 adds the effect on top of it (the reflection is then doubled, as before the fallback). Where no ray finds anything the game's reflection stays alone. Live.", rex::kDebugOnly, rex::Range{0.0, 1.0});

  REX_SETTING(i32, mcla_gpu_ssr_vehicle_rows, 1, "Diagnostic (screen-space reflections): 1 moves the reflection of a moving vehicle with the vehicle's own motion (the ambient occlusion's vehicle table), 0 treats it as the world's, which smears it (the comparison). Live.", rex::kDebugOnly, rex::Range{0, 1});

  REX_SETTING(std::string, mcla_gpu_ssr_rt, "off", "Ray traces surface reflections where the screen and its history have gaps. High traces one ray per selected pixel, including wet roads and sidewalks. Ultra raises the ray budget and reach. Needs surface reflections and ray queries. Live.", rex::Allowed("auto", "off", "high", "ultra"));

  REX_SETTING(bool, mcla_gpu_ssr_rt_single_ray, true, "Trace one ray per pixel for the RT reflection fallback. Prefer the ray with less screen coverage. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_ssr_rt_sky_miss, true, "Use visible sky for upward RT reflection misses on roads with a planar reflection. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_ssr_rt_screen_proxy, true, "Recover RT reflection hits on city proxies when their geometry agrees with the rasterized picture. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_ssr_rt_probe_misses, false, "Sample RT reflection misses at twice the reach on statistics frames. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_ssr_rt_cars, true, "Shade cars hit by the RT fallback in road reflections when the fallback covers roads. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_ray_regen_road, true, "Diagnostic (AMD FSR Ray Regeneration, reflections): give the denoiser the whole reflection of a wet road and take the game's own road view out of its answer. False: the denoiser gets only what is brighter than that view and the darker part is added back without denoising, which shows as a pattern of small tiles in rain. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_rt_denoise_v2, true, "Use the variance-guided RT denoiser when a vendor denoiser is inactive. False uses the previous filter. Applies live.", rex::kDebugOnly);
  REX_SETTING(i32, mcla_gpu_rt_denoise, -1, "Diagnostic (screen-space reflections, the ray traced fallback): RtDenoise, the filter that cleans the fallback's noise where DLSS Ray Reconstruction does not (a bilateral a-trous on the pixels the fallback made: the kernel follows the reflection, wide for a rough surface and a far hit, narrow for a near mirror, and stops at edges of depth, normal, roughness, brightness and hit distance). -1 (the default): the level of REFLECTIONS ON SURFACES gives the number of iterations (high 2, ultra 3); 0: off (the comparison); 1 to 3: that many iterations (steps of 1, 2 and 4 pixels of the half size image). Skipped by itself in a frame Ray Reconstruction takes. Live.", rex::kDebugOnly, rex::Range{-1, 3});

  REX_SETTING(bool, mcla_gpu_ssr_blue_noise, true, "Diagnostic (screen-space reflections): the reflection rays' random numbers (which way inside the surface's lobe each pixel looks) come from a blue noise tile that has no lattice in it, stepped along the R2 sequence every frame, so what the accumulation leaves of the noise is a fine grain that stays where it is. False: the first version's interleaved gradient noise, a lattice that slid across the picture 5.6 pixels a frame and read as stripes crawling over a puddle, for comparing. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_specular_occlusion, true, "Use ambient occlusion to darken planar and environment reflection fallbacks and car paint reflections. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_city_rt_shadow_selective, true, "Skip city sun rays that cannot change the shadow and shorten rays to the scene bounds. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_ssr_classify, true, "Classify surface reflection tiles to concentrate rays where they are useful. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_ssr_handoff, true, "Blend surface reflections through screen history, RT, planar and environment sources. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_ssr_resolve, true, "Diagnostic (screen-space reflections): filters wet-road normals, fades uncertain hits into the fallback, and accumulates reflections using their own motion and the receiving surface. Off uses the original centre-sample resolve. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_ssr_sparkle_resolve, true, "A/B for screen-space reflections with temporal upscaling. Preserve more of a slow reflection across sparse ray hits. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_ssr_surface_history, true, "Screen-space reflections: where a moving picture has no history for the reflected image, keep what the road's own place had last frame. Off shows the older behaviour, loose dots and blocks. Live.", rex::kDebugOnly);

  REX_SETTING(u32, mcla_gpu_ghost_log_interval, 0, "Diagnostic: log one live frame in every N with the 1280x720 scene clears "
    "and three-stripe resolves, plus all EDRAM target creations and growths. 0: off; 1: every "
    "frame. Hot reload for reproducing the frame ghost.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_glow_neutral, true, "Reduce pink and green block artifacts in reflected lamp glows. "
    "Uses the green channel for nearly gray BC1 samples and preserves the lamp tint. Applies live when the shader variant is available.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_reflection_marker, true, "Leaves out the few far city corners that have no reflection height, which drew tall dark blocks in the water. "
    "Applies live when the shader variant is available.", rex::kDebugOnly);

  REX_SETTING(std::string, mcla_gpu_glow_visibility, "soft", "How the glow of street lamps (their halo and star) and the other glow sprites decide whether they are "
    "hidden by the scene: game (the game's own: one depth test at the glow's centre, so a lamp beside a palm "
    "trunk or a pole pops fully on and off as the wind or the camera moves it by a fraction of a pixel) or "
    "soft (the share of 24 tests on a small disc round the centre scales the glow: a glow in the open is the "
    "game's, one at an edge fades over about two pixels instead of popping; the disc is the same size at every "
    "render scale). game leaves the game's own shaders, and the picture, as they are. Needs the shader pack's "
    "variant file. Live; the first time soft shows, the graphics card builds its shaders (a short stutter).", rex::kDebugOnly, rex::Allowed("game", "soft"));

  REX_SETTING(bool, mcla_gpu_gpu_based_validation, false, "With mcla_gpu_debug_layer on D3D12, enable GPU-based validation before device creation. "
    "Diagnostic; requires the matching D3D12SDKLayers.dll and a restart.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(std::string, mcla_gpu_hdr, "off", "HDR output for an HDR10 display. off: the usual picture. auto: HDR while Windows has HDR "
    "turned on for the display the game is on, following Windows' HDR switch and the display the "
    "window is moved to. on: HDR even if Windows does not say its HDR is on; where the display or "
    "the driver cannot show it the usual picture is used and the log says why. The HUD and the "
    "menus are shown at your paper white setting; the game's lights, the sun, the sky at dusk and "
    "the headlights go above it (how far: mcla_gpu_hdr_highlights). Takes effect within a moment, "
    "at the end of a frame; the picture may flicker once while the window's swap chain is made "
    "again.", rex::Allowed("off", "auto", "on"));

  REX_SETTING(bool, mcla_gpu_hdr_compose_in_present, true, "Diagnostic (HDR output): the present's passes that read the frame 1:1 add the UI layer to the "
    "scene themselves, instead of reading a float image the compose pass made of the two. On by "
    "default: one full-screen float16 pass and its image less (about 0.15 ms and 63 MiB at 4K). Off: "
    "the compose pass and its image as before, for comparing the two. A scaled present and the "
    "debug views of mcla_gpu_hdr_layers_view use the image whatever this says. Live.", rex::kDebugOnly);

  REX_SETTING(std::string, mcla_gpu_tone_mapper, "game", "Tone mapping: game uses the original curve; "
    "gt7 uses the Gran Turismo 7 curve; aces uses a cinematic ACES fit; agx uses the AgX curve. "
    "Changes apply live.", rex::Allowed("game", "gt7", "aces", "agx"));

  REX_SETTING(f64, mcla_gpu_hdr_highlights, 2.0, "HDR output with the game tone mapper: how far the game's lights, the sun, the sky at dusk and the headlights go above "
    "the game's white: 1 normal, 1.5 bright, 2 brighter, 3 brightest. It is the steepness of the "
    "HDR curve above where it leaves the game's, so the brightest light stays under the display's "
    "peak whatever it is. Changes at once, also in the world behind the pause menu and the map; "
    "nothing happens while HDR output is off.", rex::Range{1.0, 4.0});

  REX_SETTING(i32, mcla_gpu_hdr_layers_view, 0, "Diagnostic (HDR output): what a frame whose UI was kept as a layer shows. 0 the frame, 1 the "
    "UI layer alone, 2 the scene alone, 3 the UI's coverage as grey, 4 magenta where the scene "
    "is above the game's white, 5 the float scene's difference from the 8-bit scene times 16. "
    "Frames without layers show the front buffer whatever this says. Live.", rex::kDebugOnly, rex::Range{0, 5});

  REX_SETTING(f64, mcla_gpu_hdr_paper_white_nits, 0.0, "How bright the game's white is in HDR, in nits (Windows' own slider covers 80 to 480). 0: "
    "the Windows SDR content brightness setting, or 200 when Windows does not report it. "
    "Changes at once.", rex::Range{0.0, 10000.0});

  REX_SETTING(f64, mcla_gpu_hdr_peak_nits, 0.0, "The brightest level HDR output may reach, in nits (200 to 4000 covers most displays). 0: "
    "what the display reports, or 1000 when it reports nothing. Changes at once.", rex::Range{0.0, 10000.0});

  REX_SETTING(bool, mcla_gpu_hdr_test_pattern, false, "In HDR, shows brightness bars instead of the game. The top row starts at 100 nits and "
    "doubles every 4 bars, to see where the display stops showing steps; the bottom left is "
    "paper white and the bottom right the same bars rolled off to the peak setting. It covers the "
    "whole picture, the menus too. The pause menu's TEST PATTERN row shows it only while that row "
    "is highlighted and never saves it; set on the command line it stays on for the run. Changes at "
    "once.");

  REX_SETTING(std::string, mcla_gpu_headlights, "auto", "Headlights: the cars' headlights light the road, the world and the other cars at night (the game's own only glow). Your car, the "
    "nearest opponents and the nearest traffic cars each get a spot light in front of them, up to four at a time, from dusk to dawn. "
    "on is the one level; off leaves the night as the game has it. Legacy auto uses On. Costs the graphics card a little at night, "
    "only on the pixels the beams reach. Live; the first time the headlights show, the graphics card builds the lit shaders' variants "
    "(a short stutter).", rex::Allowed("auto", "off", "on"));

  REX_SETTING(std::string, mcla_gpu_neon_light, "auto", "Neon light: the neon underglow of a car lights the ground, the kerbs, the walls and the other cars near it, in the neon's own "
    "colour and pulse. on is the one level; off leaves the neon as the game has it (its own glow under the car). Legacy auto uses On. "
    "It costs the graphics card a little, only while a car with its neon lit is in view, and only on the pixels the neon reaches (a "
    "few metres round the car). Live; the first time it shows, the graphics card builds its pipeline (a short stutter).", rex::Allowed("auto", "off", "on"));

  REX_SETTING(std::string, mcla_gpu_light_bounce, "on", "Light reflected from headlights, tail lights, neon, street lamps and decorative lights. Applies live.", rex::Allowed("off", "on"));

  REX_SETTING(i32, mcla_gpu_headlight_shoulder, 3, "Diagnostic: soften bright headlight pools near the car. Zero keeps the original beam. Full reach returns at 20 metres. Live.", rex::kDebugOnly, rex::Range{0, 5});

  REX_SETTING(f64, mcla_gpu_headlight_strength, 1.0, "Diagnostic: how strong the headlights are, a number their light is multiplied by (1: the built-in look; 0: none). "
    "Live.", rex::kDebugOnly, rex::Range{0.0, 8.0});

  REX_SETTING(bool, mcla_gpu_headlight_vehicle_response, true, "Use the calibrated deferred headlight response on vehicle finishes. Off uses full beam strength on those finishes. Live.", rex::kDebugOnly);

  REX_SETTING(f64, mcla_gpu_headlight_range, 70.0, "Diagnostic: how far a headlight reaches, in metres (the light falls to nothing there). Live.", rex::kDebugOnly, rex::Range{10.0, 200.0});

  REX_SETTING(f64, mcla_gpu_headlight_cone, 38.0, "Diagnostic: the headlight cone's outer half angle in degrees (the full light is inside a third of it). Live.", rex::kDebugOnly, rex::Range{10.0, 70.0});

  REX_SETTING(i32, mcla_gpu_headlight_night, -1, "Diagnostic: when the headlights are on. -1: from the game's own lights (each car's headlight points say whether "
    "they are on: 2.0 at night, 0 by day), and from the sun's height for a car whose points were not seen (night below "
    "3 degrees, none above 12; the default). 0: never. 1: always, by the sun's rule alone, to see them by day. Live.", rex::kDebugOnly, rex::Range{-1, 1});

  REX_SETTING(bool, mcla_gpu_headlight_edge, true, "Diagnostic: how the headlights pick the cars at the edge of the frame. On (the default): a car is worth what its beam "
    "adds to the picture, not where its lamp is, and a car the game stops drawing because it left the frame keeps its light while its beam is still in the view "
    "(up to 1.5 seconds), fading with the beam and with its distance. Off: the first version, a light dropped within 8 frames of the game's last draw of its car, and "
    "a car whose lamp is off the screen counted at 0.35. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_headlight_log, false, "Diagnostic: logs a census line of the headlights every 300 frames, with '[headlights]' in front: the sun and the "
    "night factor, the lens draws seen, the cars with a front lens, the lights picked with their place and axis, and the "
    "draws that took the variant. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_lock_ahead_verify, false, "Diagnostic: a lock whose pages an earlier lock read ahead still reads them from the pool (it "
    "waits for the GPU as before), and the bytes are compared with the ones kept. Reported in the "
    "log with the prefix 'lock read-ahead check:' (an error line for every page that differs, the "
    "first 8). The vinyl editor is where it counts. Off: nothing is done.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mcla_gpu_lock_dump, false, "Diagnostic: after a Lock write-back, every 8888 level the locked range "
                    "covers is decoded from guest memory and written as "
                    "mcla_gpu_lock_<serial>_<base>_<w>x<h>_L<level>.tga next to the executable "
                    "(the vinyl's mip chain).", rex::kDebugOnly);

  REX_SETTING(std::string, mcla_gpu_low_latency, "auto", "The GPU vendor's latency reducer: NVIDIA Reflex on an NVIDIA GPU, AMD Anti-Lag 2 on an AMD "
    "one. It holds the game back at the start of a frame just long enough that the frame meets a "
    "free GPU: less input lag when the GPU is the limit, at the price of some frame rate when "
    "it is. auto (Reflex on; Anti-Lag 2 off until it has been tried on a Radeon), off, on, or "
    "boost (Reflex's On + Boost: the GPU clocks stay high; Anti-Lag 2 has no boost and takes it "
    "as on). Where the GPU, the driver or the graphics API has no reducer the pause menu has no "
    "row for it and it stays off whatever this says (the log says why at start). While frame "
    "generation runs (mcla_gpu_frame_generation) it is on whatever this says. Live.");

  REX_SETTING(bool, mcla_gpu_luminance_scale_fix, true, "Fix: the game's auto-exposure (how bright the picture is made, which adapts over time) measures the "
    "same part of the screen at render scales above 1x as at 1x. The game averages the brightness of the "
    "frame from a small set of taps a fixed number of pixels apart; at 2x or 3x the same taps cover a "
    "half or a third of the area they covered at 1x (28% of the picture at 3x), so a small bright light "
    "(a lamp, a lit window, a tail light) moving in and out of one of them can make the brightness pump "
    "or flicker, most at night. This makes each tap average the pixels it stands for. At a render scale "
    "of 1x the picture is the same either way. Off: the game's own taps. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_memory_census, false, "Watch every vertex and index range the executed draws read, the way the buffer "
    "cache will, and log every 600 frames what that cache would upload. Diagnostic: it write-protects guest pages.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mcla_gpu_mirror_class, false, "Debug, the rear view mirror: the rear view mirror's draws (the ones whose viewport is the mirror's rectangle, "
    "rearview_window_*) are their own class: they skip the per-draw work of the main view's effects (ambient occlusion, contact shadows, "
    "sun shafts, volumetric light, car reflections, the car dump and frame, the headlights, the light shadows), which would otherwise see "
    "a second camera's draws. Use mcla_gpu_mirror_census to count and time the draws even when classification is off. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_mirror_glass, false, "Debug, the side mirrors without ray tracing: runs the glass finder on any card, whatever the SIDE MIRRORS row says (the row runs it by itself "
    "while its view runs). It finds the car's two mirror glasses among its draws by their shape (a small flat patch, a pair across the car at one height facing back and inward, as the ray traced side "
    "mirrors do) and publishes whether a side mirror is on the picture and wide enough to be worth a view. Nothing is drawn by it. While it is off and the row's view is not running nothing is read and nothing "
    "is published. Live.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_mirror_view, 0, "Debug: force the shared rear view. 0 follows MIRRORS, 1 uses the production size, 2 to 4 choose the legacy test sizes, and 5 and 6 use 1280 or 2560 pixels. Live.", rex::kDebugOnly, rex::Range{0, 6});

  REX_SETTING(bool, mcla_gpu_mirror_overlay, false, "Debug, mirror overlay: the car's two side mirror glasses are drawn again at the end of the scene, after the HUD "
    "mirror, showing the shared rear view where each pixel's reflected ray goes: a mirror that shows the street behind on a graphics card that cannot ray "
    "trace. The MIRRORS row turns this on by itself while its view runs; this switch is for a forced view (mcla_gpu_mirror_view 1 to 4, which otherwise leave "
    "the overlay to it). Off (the default): the row decides. Needs the view and mcla_gpu_mirror_glass on (the row runs both) and the guest half of the shared "
    "view (the mirror camera's field of view); where the ray traced side mirrors are on they win and this does nothing. Live.", rex::kDebugOnly);

  REX_SETTING(f64, mcla_gpu_mirror_view_t0, 20.0, "Debug, mirror overlay distance: the distance in metres beyond the mirror glass at which the glass overlay's lookup is exact "
    "(the glass is ahead of the eye the rear view is drawn from, so what is nearer or farther than this is shifted: 20 is the design's). Between 3 and 200. "
    "Live.", rex::kDebugOnly, rex::Range{3.0, 200.0});

  REX_SETTING(std::string, mcla_gpu_msaa, "2", "MSAA of the images of the screen the game multisamples: off (1 sample), 2 (the "
    "console's), 4 or 8 samples on the host. The game itself always draws its own 2 sample layout; the host gives "
    "its images of the screen the samples chosen here, so its pause menu and map world view, which the game draws "
    "with 4 samples, get the same as the game view. Targets the game does not multisample, or that are not images "
    "of the screen, keep the game's samples. Live: a change is made between two frames, after the pipelines for "
    "the new sample count are made. While an upscaler (mcla_gpu_upscaler) runs, MSAA is 1 sample whatever this "
    "says (the upscaler smooths the picture, and MSAA under it only costs time); the choice is kept and comes back "
    "when the upscaler is off.");

  REX_SETTING(bool, mcla_gpu_msaa_with_upscaler, false, "While FSR or DLSS draws the scene, keep the MSAA level of mcla_gpu_msaa (2, 4 or 8 samples) "
    "instead of 1 sample. The upscaler then gets a scene whose edges and alpha tested foliage are "
    "already smoothed by the sample coverage, and has less aliasing to average over its jitter; it "
    "costs the multisampled scene at the render size. The upscaler's masks (mcla_gpu_upscaler_masks) "
    "are not affected: they are drawn into coverage images with the same samples and averaged, so "
    "the two switches are independent. For A/B. Live (read at start too).", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_noise_resolve_contact, true, "Diagnostic: controls mcla_gpu_noise_resolve_no_upscaler for the contact shadows' march and the ray traced sun rays of the car and the city (the occlusion's own history over the contact image). "
    "True (the default): it varies its noise every frame and resolves it with its own history, as the master switch says. False: it keeps the first fixes' fixed blue pattern while the others "
    "go on as the master switch says. The master switch off wins (nothing varies). Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_noise_resolve_shafts, true, "Diagnostic: controls mcla_gpu_noise_resolve_no_upscaler for the sun shafts' ray starts (the blurred image's history). "
    "True (the default): it varies its noise every frame and resolves it with its own history, as the master switch says. False: it keeps the first fixes' fixed blue pattern while the others "
    "go on as the master switch says. The master switch off wins (nothing varies). Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_noise_resolve_cone, true, "Diagnostic: controls mcla_gpu_noise_resolve_no_upscaler for the car reflection cone's turn (the denoise's third pass). "
    "True (the default): it varies its noise every frame and resolves it with its own history, as the master switch says. False: it keeps the first fixes' fixed blue pattern while the others "
    "go on as the master switch says. The master switch off wins (nothing varies). Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_noise_blue, true, "Diagnostic: the other stochastic passes' sampling noise (the ray traced car occlusion's and reflection cones' directions, the sun shafts' ray starts, "
    "the fog's sample offsets, the sun shadow filter's disk turn and the city reflections' sun and lamp samples) comes from the blue noise tile stepped "
    "along the R2 sequence every frame, so what the filters and the average over frames leave of it is a fine grain no pattern can be read from. False: the "
    "first versions' interleaved gradient noise, a lattice whose leftovers show as thin diagonal lines, for comparing. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_noise_held, true, "Diagnostic: a scene the harness holds still (the trailer toolkit's stills, scene_at) shows the same game frame number in every frame, so the noise of "
    "every stochastic effect (the occlusion, the sun rays, the reflection cone, the shafts, the shadow filter) stood on one sample for ever and its history "
    "averaged copies of it. True: the noise index also counts the frames the scene's number has been held, so a held scene keeps varying (a picture taken "
    "after the same number of frames is still repeatable). False: the scene's own number alone, for pictures that must match whatever number of frames was "
    "waited. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_noise_resolve_no_upscaler, true, "Diagnostic: with no temporal upscaler running (plain MSAA, the default) the contact shadows' march, the ray traced sun rays of the car and the city, "
    "the sun shafts' ray starts and the car reflection cone's turn changed their noise every frame only while an upscaler averaged it; without one they held one pattern. "
    "True: the noise changes every frame here too, and each effect resolves it itself: the contact shadows and the sun rays through the occlusion's own history (reprojected by depth and the "
    "camera, 12 frames), the shafts and the reflection cone through a short history of their own. False: the first fixes' fixed blue pattern without an upscaler. Live.", rex::kDebugOnly);
  REX_SETTING(i32, mcla_gpu_rtao_rays, 0, "Debug: Rays per traced AO pixel. 0 uses the GPU budget. Live.", rex::kDebugOnly, rex::Range{0, 4});
  REX_SETTING(f64, mcla_gpu_rtao_reach, 0.0, "Debug: Ray reach in metres. 0 takes the AO intensity radius share. Live.", rex::kDebugOnly, rex::Range{0.0, 2.5});
  REX_SETTING(f64, mcla_gpu_rtao_range, 0.0, "Debug: Maximum distance to a traced AO receiver in metres. 0 uses the scene's safe range up to 90 m. Live.", rex::kDebugOnly, rex::Range{0.0, 90.0});
  REX_SETTING(i32, mcla_gpu_rtao_scale, 0, "Debug: Traced AO size divisor. 1 renders full size, 2 half size, 4 quarter size, and 0 uses half size by default. Live.", rex::kDebugOnly, rex::Range{0, 4});
  REX_SETTING(bool, mcla_gpu_rtao_quarter_at_4k, true, "Debug: trace and denoise RT ambient occlusion at quarter size in exterior views at 2160 render lines and above. Applies when trace scale is automatic. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_rtao_reuse_trace_validity, true, "Debug: Use the RT ambient occlusion trace validity in the temporal and spatial filters. Live.", rex::kDebugOnly);

  REX_SETTING(std::string, mcla_gpu_rtao_alpha, "auto", "Debug: How traced AO handles cut-outs. Auto uses exact alpha on strong RT GPUs and stochastic alpha otherwise. Live.", rex::kDebugOnly, rex::Allowed("auto", "exact", "stochastic", "opaque", "exclude"));
  REX_SETTING(std::string, mcla_gpu_rtao_screen, "world", "Debug: Screen-space contribution to traced AO. World (default) takes the darker term on world surfaces, auto uses it for fallback, off disables it, and on takes it everywhere. Live.", rex::kDebugOnly, rex::Allowed("auto", "off", "on", "world"));
  REX_SETTING(std::string, mcla_gpu_rtao_interior, "auto", "Debug: Cockpit AO policy. Auto probes the cabin, screen keeps screen-space AO inside it, and rt always traces it. Live.", rex::kDebugOnly, rex::Allowed("auto", "screen", "rt"));
  REX_SETTING(i32, mcla_gpu_rtao_check, 0, "Debug: Traced AO identity check. 0 draws the result, 1 writes open visibility, and 2 writes fully occluded visibility. Live.", rex::kDebugOnly, rex::Range{0, 2});
  REX_SETTING(i32, mcla_gpu_rtao_view, 0, "Debug: Traced AO debug image. 0 is the result, 1 raw, 2 filtered, 3 coverage, 4 history length, 5 rays, and 6 vehicle IDs. Live.", rex::kDebugOnly, rex::Range{0, 6});
  REX_SETTING(i32, mcla_gpu_rtao_blend_car, 0, "Debug: Keep the car pass's occlusion term in a traced AO frame for comparison. 0 combines only its sun term. Live.", rex::kDebugOnly, rex::Range{0, 1});

  REX_SETTING(std::string, mcla_gpu_rt_lights, "off", "Ray traces shadows from nearby neon and street lamps in the deferred light pass. Live.", rex::Allowed("auto", "off", "on"));

  REX_SETTING(bool, mcla_gpu_rt_lights_history_free, false, "Debug: Run local NRD shadows without per-light history for comparison. Live.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_nrd_fault_every, 0, "Debug: make NRD SIGMA's descriptor sets fail on purpose, to see the fallback frame. Every Nth frame, the first mcla_gpu_nrd_fault_burst frames of each period of N, the NRD component finds no set for its fourth dispatch, as when the descriptor heap is full: that frame's lights take the owned filter, one line in the log names the cause, and NRD is asked again on the next frame. 0 (the default) is off. Needs an NRD component built from the same game revision. Live.", rex::kDebugOnly, rex::Range{0, 100000});

  REX_SETTING(i32, mcla_gpu_nrd_fault_burst, 1, "Debug: with mcla_gpu_nrd_fault_every, how many frames in a row fail at the start of each period; 3 in a row ends local NRD for the session, as a full descriptor heap would. Live.", rex::kDebugOnly, rex::Range{1, 64});

  REX_SETTING(i32, mcla_gpu_rt_lights_k, 0, "Debug: how many lights get a ray (the top K), 1 to 9; 0 (the default) is the level's (3, and 6 at the largest LIGHT SHADOWS level). A group of three lights is one "
    "set of images: 1 to 3 lights cost one group, 4 to 6 two, 7 to 9 three. Headlights come first, then neon, then the nearest street lamps. Live.", rex::kDebugOnly, rex::Range{0, 9});

  REX_SETTING(f64, mcla_gpu_rt_lights_radius, 0.0, "Debug: the radius of a light's disc in metres for mcla_gpu_rt_lights (the rays go to points of the disc, so a larger radius softens the edge of the shadow); 0 (the "
    "default) is by kind of light: a headlight's lens 7 cm, a street lamp's head 25 cm, neon 45 cm. 0 to 2. Live.", rex::kDebugOnly, rex::Range{0.0, 2.0});

  REX_SETTING(i32, mcla_gpu_rt_lights_rays, 1, "Debug: rays to each light for every pixel the light reaches, for mcla_gpu_rt_lights, 1 to 4 (the strata of the light's disc: more rays, less noise, more cost). Live.", rex::kDebugOnly, rex::Range{1, 4});

  REX_SETTING(i32, mcla_gpu_rt_lights_view, 0, "Debug: with mcla_gpu_rt_lights, draw the visibility instead of the light: 1 the filtered visibility of each light that has a ray (red where the light is blocked, "
    "green where it arrives), 2 the raw one (before the filter). 0 is the picture. Live.", rex::kDebugOnly, rex::Range{0, 2});

  REX_SETTING(i32, mcla_gpu_rt_lights_check, 0, "Debug: the identity test of mcla_gpu_rt_lights. 1: the pass traces its rays (and costs its time) but writes every visibility as 1, so the picture must be the same, "
    "bit for bit, as with the pass off; 2: every visibility the light reaches is 0 (the lights with a ray vanish, a street lamp the game lights is taken away in full). 0 "
    "is the pass. Live.", rex::kDebugOnly, rex::Range{0, 2});

  REX_SETTING(i32, mcla_gpu_rt_lights_scale, 0, "Debug: the size the ray traced light visibility is traced at, for mcla_gpu_rt_lights. 0 (the default): half of the occlusion's traced size on each axis where that is taller than 720 lines, else the "
    "whole of it (the memory: 28 bytes a texel, 14 MiB at 1080p and at 4K, 25 MiB at 1440p); 1: always the whole traced size (about 4 times the rays and the memory at 1080p and 4K: the picture to compare with); 2: half wherever the size allows. Live.", rex::kDebugOnly, rex::Range{0, 2});

  REX_SETTING(i32, mcla_gpu_rt_lights_lamp_slot, 0, "Diagnostic (ray traced light selection): which lights get a ray for mcla_gpu_rt_lights. 0 (the default): headlights first, then neon, then the nearest street lamps, so three cars with their headlights on "
    "(a car's pair is one light) leave no ray for any street lamp. 1: with K of 2 or more and no street lamp among the picked lights, the last channel goes to the strongest street lamp in the light pass's list instead (the headlights and neon above it keep theirs). Live.", rex::kDebugOnly, rex::Range{0, 1});

  REX_SETTING(i32, mcla_gpu_rtao_history, 32, "Debug: ray traced ambient occlusion history cap in frames. 1 disables temporal accumulation. Live.", rex::kDebugOnly, rex::Range{1, 64});

  REX_SETTING(std::string, mcla_gpu_rtao_denoise, "auto", "Debug: Auto uses the shared AO temporal filter. Ours uses the previous RT denoiser. Off sends raw visibility to compose. Live.", rex::kDebugOnly, rex::Allowed("auto", "ours", "off"));
  REX_SETTING(bool, mcla_gpu_rtao_spatial_resolve, false, "Debug: prefilter one-ray ambient occlusion samples and apply a wider bilateral resolve to mature world surfaces. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_rtao_cabin_guide, false, "Debug: match reduced-resolution RT AO traces to their guide surface in the cockpit. Live.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_rtao_raw_scale, 2, "Debug: ray traced ambient occlusion trace divisor for DLSS Ray Reconstruction raw frames. 2 is half size, 1 is full size. Live.", rex::kDebugOnly, rex::Range{1, 2});

  REX_SETTING(bool, mcla_gpu_object_names, false, "Give the GPU's textures, buffers, shaders and pipelines their debug names, which "
    "RenderDoc, PIX, Nsight Graphics and the D3D12 debug layer show. A name costs a few "
    "microseconds, and a world loads hundreds of textures in one frame, so they are set only "
    "when something can read them: on their own when RenderDoc, PIX or Nsight Graphics started "
    "the game, with mcla_gpu_debug_layer, and with mcla_gpu_perf_markers. This turns them on for "
    "a tool that does not load a DLL (Radeon GPU Profiler) or that attaches later. Read when the "
    "device opens.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mcla_gpu_draw_timing, false, "Time draw preparation and the geometry cache for the render-thread log. Scene profiling and render CPU comparisons also request these timings.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mcla_gpu_frame_timing, false, "Measure GPU frame and overlay time. Pass timing also includes these measurements.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mcla_gpu_metal_frame_log, false, "Log Metal frame, presentation and shader creation timings. Read when the renderer starts.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mcla_gpu_metal_hitch_stack, false, "Sample slow render and guest thread stacks on Metal. Read when the renderer starts.", rex::kDebugOnly, rex::kRequiresRestart);
  REX_SETTING(i32, mcla_gpu_metal_hitch_plant, 0, "Plant a render-thread hitch every N frames: positive spins, negative sleeps, zero disables it. Requires mcla_gpu_metal_hitch_stack.", rex::kDebugOnly, rex::Range{-100000, 100000});

  REX_SETTING(bool, mcla_gpu_mirror_census, false, "Count and time the rear-view mirror's draws in the renderer log.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mcla_gpu_gate_unused_rt_scene, true, "Skip ray tracing scene preparation and camera tracking when no effect needs them. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_skip_identity_bloom, true, "Use the game's bloom shader at its native render scale. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_pass_timing, false, "Measure GPU time per pass: a timestamp at every pass boundary (target change, resolve, "
    "clear, present, overlay), summed per pass and logged by cost with the frame statistics. "
    "A measurement for the performance work, off by "
    "default.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(i32, mcla_gpu_pass_timing_frames, 3600, "Presented frames in each pass timing window: with "
    "mcla_gpu_pass_timing on, one summary line every this many frames. Shorter windows make "
    "timing runs on a slow GPU shorter.", rex::Range{60, 3600}, rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_shadow_ledger, false, "Measure sun cascade submission and camera motion during daylight.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_shadow_schedule, true, "Reuse far sun cascades while the camera and casters stay within their update limits.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_car_shadow_reuse, true, "Reuse the car shadow map while the caster and sun stay within their update limits.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_light_shadow_bands, true, "Size local shadow tiles by distance and reuse stable distant views.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_shadow_visible_far, true, "Fit enhanced sun cascade distances to recent visible depth. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_shadow_stable_fit, true, "Align enhanced sun cascades to the world and snap them to shadow texels. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_shadow_filter_early_out, true, "Skip remaining sun shadow samples when the PCSS probes agree. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_traffic_shadows_reach, true, "Skip traffic and opponent draws that cannot reach a sun cascade. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_motion_blur_log, false, "Diagnostic: log one line a frame with the length of the game's motion blur streak as drawn, for the vehicles and for the world, in guest pixels (the paused car effect test reads it). Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_pause_car_blur_fix, true, "In a menu that stops the game (pause, map, photo mode, offline) the vehicles get nothing from the game's own matrices: those change from frame to frame there and smear a car that stands still. Off, for A/B pictures: the game's own matrices. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_pause_car_blur_keep, true, "In a menu that stops the game each part of a car keeps the motion blur play last drew for it, as the camera saw it and at the length of a 30 fps frame, with MOTION BLUR on, so a car the camera was following stays sharp. Needs mcla_gpu_pause_car_blur_fix. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_pause_car_blur_steady, true, "A paused car keeps one answer for each part for the whole pause: the part is recognised by the places of its draws, and only the main view's draws count. Off, for comparison: parts are matched anew each paused frame, which can flip a part between blurred and sharp. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_pause_vehicle_vectors, false, "Diagnostic: in the pause menu's world, the garage and the map, take the game's own per-vehicle motion for a "
    "vehicle's pixels in the temporal upscalers' motion vectors, as in the game view. Off (the default): a vehicle "
    "there takes the camera's motion like the world (a car in the garage is still while the camera orbits it, and "
    "the game's slots for the vehicles are not trusted in those frames). Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_pause_world_fx, true, "Use the enabled lighting, volumetric and surface reflection effects in the city behind the pause menu and in photo mode. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_online_view_legacy, false, "Classify four-sample online driving as a menu world for comparison. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_garage_fx, true, "Use enhanced surface reflections and lighting in the garage. Live.", rex::kDebugOnly);


  REX_SETTING(bool, mcla_gpu_perf_markers, false, "Name the frame's phases in the command lists for GPU profilers: PIX events on D3D12, "
    "debug utils labels on Vulkan; how deep, mcla_gpu_perf_markers_level. Nsight GPU "
    "Trace's multi-pass metrics need them. Off: no label is recorded. Read when a frame "
    "starts.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_perf_markers_level, 1, "How deep mcla_gpu_perf_markers names the frame. 0: Frame alone. 1: Frame and its phases "
    "(Scene, EndOfFrame, Present, Overlay) -- the same in every frame, what Nsight's multi-pass "
    "metrics need. 2: also a label per guest clear, resolve, composite and Lock write-back "
    "inside Scene; their count changes from frame to frame, so multi-pass metrics drop them. "
    "Read when a frame starts.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_pipeline_warm, true, "Move costly pipelines that a draw had to wait for earlier in the next start's pipeline cache. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_pipeline_trace, false, "Log the queue and build times of pipelines requested by draws while they are pending. Takes effect on restart.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mcla_gpu_ui_sharp_background, true, "Draw with the original UI shader when its pipeline is ready while the sharper one builds. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_pipeline_cache, true, "Keep the pipelines the game asked for across sessions: their keys go to "
    "cache/mcla_gpu_pipelines_<backend>.bin beside the executable on exit, and are read back at start -- the other "
    "backend's file too, so what one API saw is ready in the other. Off: nothing is read, recorded or written.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mcla_gpu_vulkan_pipeline_cache, true, "Load and save Plume's compiled Vulkan pipeline cache. "
    "Turn off for timing comparisons with a fresh Plume cache each run. Read when the device opens.",
    rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mcla_gpu_present_dither, true, "Adds a faint noise, at most half of one colour step of the screen, to the finished picture "
    "just before it is shown, so that smooth gradients (the sky at dusk) show fewer bands. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_present_release, true, "Release the guest's Swap as soon as the render thread has read the last guest memory a "
    "present needs (after the scene's end-of-frame work and the front buffer's texture), and "
    "before it submits the frame and presents. Without it the guest waits for the whole present, "
    "about 0.2 ms a frame at 240 FPS. Not used with mcla_gpu_vsync, nor when the previous present "
    "took longer than 1 ms after that point (the GPU is behind): the guest then waits as before, "
    "so it never runs more than that ahead.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mcla_gpu_present_release_check, false, "Diagnostic, with mcla_gpu_present_release: checks what that rests on. It releases the guest at "
    "every guest present (also when the GPU is behind), and from the release to the end of the "
    "present it counts, and logs the first 16, each read or write of guest memory by the render "
    "thread. The count is in the '[gpu] present release:' line at shutdown; it must be 0.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mcla_gpu_present_wait, false, "Pace presents with the swap chain's latency wait (DXGI waitable object / "
    "VK_KHR_present_wait) when the device has it. On D3D12 Plume then presents with sync "
    "interval 0 and the wait alone paces the frame, so measure before turning it on.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(std::string, mcla_gpu_preset, "vanilla", "Graphics preset: the look of the four effect pages (IMAGE QUALITY, LIGHTING AND SHADOWS, REFLECTIONS, WORLD DETAIL) in one choice. "
    "vanilla, enhanced, enhanced_rt (requires ray tracing) or custom (your own choices on those pages). "
    "On first start the game chooses the recommended preset for your graphics card. While a preset "
    "other than custom is chosen, its values are used for every row of those pages and are not written to larecomp.toml; changing any one of "
    "those rows in the pause menu switches this to custom and keeps the values (mcla_gpu_preset_from remembers the preset they came from). "
    "DISPLAY and UPSCALING are never changed by a preset. A larecomp.toml that has graphics values and no line for this setting (written "
    "before presets) starts as custom, so nothing changes. A value for a single row on the command line or in the environment wins over "
    "the preset and is never saved. Live.", rex::Allowed("vanilla", "enhanced", "enhanced_rt", "custom", "enhanced_ultra", "enhanced_rt_ultra"));

  REX_SETTING(std::string, mcla_gpu_preset_from, "none", "Diagnostic: the preset a custom set of rows started from (a named preset, or none): rows that larecomp.toml does not name take that preset's "
    "value, so a row added in a later version follows the preset the player began with. Set by the game when a change in the pause menu "
    "turns a preset into custom; none for a larecomp.toml written before presets. Live.", rex::kDebugOnly, rex::Allowed("none", "vanilla", "enhanced", "enhanced_rt", "enhanced_ultra", "enhanced_rt_ultra"));

  REX_SETTING(u32, mcla_gpu_process_memory_log, 0, "Diagnostic: every this many frames, log what the process's memory is made of (the commit "
    "charge and working set, the committed address space by kind, the private regions by size, "
    "the process heaps, the biggest regions). It walks the whole address space, which takes "
    "some milliseconds on the render thread each time. 0: off.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_readable_cache, true, "Ask the guest heap whether a guest range is readable once a guest frame per 4 KiB page "
    "instead of once a draw: the capture checks about ten ranges a draw, and each check takes "
    "the heap's lock (about 0.2 ms a frame at 2,600 draws). The pages found readable are "
    "forgotten at every present. A page the guest unmaps within the frame and that a later draw "
    "still points at would be read as before the unmapping (the memory stays mapped, so it "
    "cannot fault); off asks the heap at every check, as before.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mcla_gpu_readable_cache_check, false, "Diagnostic, with mcla_gpu_readable_cache: also ask the heap at every check the cache answers, "
    "and count and log (the first 16) the answers that differ. The count is in the "
    "'[gpu] readable cache:' line at shutdown; it must be 0. The heap is asked as often as without "
    "the cache.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(std::string, mcla_gpu_reflection_resolution, "auto", "Controls the detail of the planar reflection used by wet roads, windows and water. "
    "Game keeps the original 256x256 view. High and Ultra use bilinear filtering and start at 512x512 and 768x768 at 720p. "
    "Both grow with render output and reach 1536x1536 at 4K. At 720p the views use about 7 MiB and 16 MiB. "
    "At the cap they use about 63 MiB each, including colour, depth and resolve. Auto follows the hardware class. Live.", rex::Allowed("auto", "game", "high", "ultra"));

  REX_SETTING(f64, mcla_gpu_reflection_scale, 0.0, "Diagnostic: the road reflection's size as a multiple of the game's 256x256 (any step of 0.05), "
    "instead of what mcla_gpu_reflection_resolution says. 0: the setting's. Live.", rex::kDebugOnly, rex::Range{0.0, 4.0});
  REX_SETTING(bool, mcla_gpu_road_mirror_blur, false, "Soften the wet road's planar reflection and fade it with distance. Live.", rex::kDebugOnly);

  REX_SETTING(f64, mcla_gpu_resolution_scale, 0.0, "Render scale: every render target that is an image of the screen (the scene, the UI, the "
    "post-processing sized from the screen) is this many times the guest's in each direction, from "
    "0.1 to 3 in steps of 0.05 (0.1 = 128x72, 0.75 = 960x540, 1.5 = 1920x1080, 2 = 2560x1440, 3 = 3840x2160 from "
    "720p; other values go to the nearest step, and outside 0.1 to 3 to the nearer end). 0, the "
    "default: the screen's -- the window's 16:9 area over the game's 1280x720, followed while the "
    "game runs (fullscreen, a resized window): the picture is drawn at the size of the window "
    "(\"Render Scale 100%\" in the pause menu); above it is supersampling. Not used while a "
    "temporal upscaler (mcla_gpu_upscaler) runs: its output is always the screen's, and the scene "
    "is drawn at its mode's share of that. Not used either while mcla_gpu_fsr is on with a preset "
    "(mcla_gpu_fsr_preset). Live: the images are made again at the new scale at a frame boundary, "
    "once the value has stood for a moment (and, while an upscaler runs, once its context for the "
    "new sizes is ready); a scale whose images the card cannot make (video memory is short) is not "
    "made: the old one is kept, the pause menu's RENDER SCALE row says LIMITED and the log says so. "
    "The guest keeps seeing its own sizes.");

  REX_SETTING(bool, mcla_gpu_resolve_texture_copy, true,
    "Use a GPU texture copy for matching single-sample RGBA8 resolves that need no conversion. Live.",
    rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_resolve_7e3_ceiling, true, "A resolve of a 7e3 colour target (k_2_10_10_10_FLOAT, the 3D scene) clamps "
                    "each sample's red, green and blue to what the console's target holds, as "
                    "Xenia does: 0 to 31.875 as stored, which with the game's exponent bias of 4 "
                    "is a colour of 1.99 at most. The host's float16 target holds far more, "
                    "and the tone map and the bloom then see lights the console never had: a "
                    "red underglow pool is white in the middle instead of pink. Off: no clamp. "
                    "Not applied to a frame that can carry the HDR float scene (HDR output with "
                    "the HDR pack loaded and no FXAA or SMAA running): its tone map wants the "
                    "range. "
                    "A/B switch.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_resolve_fill_half_pixel, true, "With mcla_gpu_resolution_scale above 1, a resolve of a scaled target reads "
                    "its first host columns and rows -- the half-pixel gap no full-screen draw "
                    "covers -- from the first one surely covered, as Xenia's "
                    "resolve_resolution_scale_fill_half_pixel_offset does. Off: "
                    "the gap keeps whatever was there, a 1-pixel line on the top and left "
                    "edges. A/B switch.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_resolve_memory_check, false, "Diagnostic, slow: every encode also runs at once into a second, reference pool (what "
    "mcla_gpu_resolve_memory_encode_delay 0 gives), and at each reader of the real pool (decode, "
    "vertex copy, lock write-back) and for the whole pool every 600 frames the bytes are compared "
    "with it. Reported in the log with the prefix 'resolve memory check:' every 600 frames and "
    "at shutdown (RESULT PASS or FAIL). For wrong or flickering textures that the delayed encode "
    "may cause: the answer is in the log. Off: nothing is done.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(u32, mcla_gpu_resolve_memory_encode_delay, 2, "Frames a colour resolve's encode into the resolve memory (and that of a depth resolve into "
    "k_8_8_8_8) may wait. 0: every "
    "encode of a frame is recorded at its end. N: recorded once a reader or writer "
    "of its pages needs it, or after N frames; a resolve that rewrites the same rectangle "
    "replaces it before it runs, so most are never recorded (75% on a drive). 2 by default: on a "
    "Radeon iGPU 57 FPS against 52 at 0. At most 120. Hot reload.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_road_reflection_cars_test, 0, "Debug test, live, never saved: lets the game's own code draw cars into the wet-road reflection. 0 = off "
    "(the game as it is). 1 = the player's car. 2 = the player's car and the traffic. It opens the game's "
    "phase-2 vehicle draw (a camera mirrored about the player's ground height) only while a car is driven, "
    "not in a menu, the pause screen, the map or the garage. It may draw nothing (the car materials may "
    "have no reflection pass) and may thin out the other reflections while on; the log (\"[road refl cars]\") "
    "says how many vehicle draws went in.", rex::kDebugOnly, rex::Range{0, 2});

  REX_SETTING(bool, mcla_gpu_scale_depth_bias, true, "With a resolution scale above 1: the slope-scaled depth bias times the scale of "
    "the draw's targets, as Xenia does -- a host pixel is 1/scale of the guest's. Off: the guest's factor "
    "unchanged (for A/B). Hot reload.", rex::kDebugOnly);

  // The scene's extra texture detail bias under an upscaler (Scene::SceneBias): live, for A/B.
  REX_SETTING(f64, mcla_gpu_scene_extra_bias, -1.0, "While an upscaler draws the scene smaller than it is shown, its textures are sampled by "
    "log2(render size / output size) levels of detail lower, as the output's size would pick, plus "
    "this many levels more. -1 is what AMD's FSR guide asks for (a sharper picture the upscaler "
    "fills in over its jitter); 0 or -0.5 sample blurrier levels, which shimmer less on fine "
    "texture detail (grass, road grain, fences) and soften it. For A/B. Live.", rex::kDebugOnly, rex::Range{-3.0, 1.0});

  REX_SETTING(bool, mcla_gpu_fetch_memo_raw, true,
    "Skip decoding texture fetch words on a repeated binding.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_resolve_layout_memo, true,
    "Reuse texture level layouts for resolve bookkeeping.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_rt_descriptor_memo, true,
    "Skip writing unchanged ray tracing scene descriptors.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_batch_constant_banks, true,
    "Reserve space together for dirty vertex and pixel constant banks.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_cpu_timing, false,
    "Log the mean and 95th percentile render-thread time per frame for each section.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_scene_profile, false, "Diagnostic (render thread timing): the render thread's time per stage of a draw "
    "(constant banks, state decode, shaders and layout, geometry, pipeline, constants, textures, upload, targets, "
    "draw), one line per window of 600 frames. Off: nothing is timed.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mcla_gpu_target_sig, false, "Debug A/B (off by default): reuse the draw target scale, sample count and depth layer when the target signature matches; off uses the full target lookup. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_layout_two_way, false, "Debug A/B: keep two recent input layouts, pipeline keys and ready pipelines. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_shader_memo_check, false, "Diagnostic: no draw takes its shaders from the frame's identity memo; every draw reads the "
    "guest's shader objects and looks the identity up in full, and the memo's answer, address, "
    "size and variant are compared with it. The differences are counted and logged (the first 16); "
    "the count is in the '[gpu] shader memo:' line at shutdown and must be 0. The lookups cost as "
    "much as without the memo.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(std::string, mcla_gpu_shadow_filter, "auto", "How the sun's shadows are filtered: game (the game's own: four taps at an angle that changes from pixel to pixel, a grainy "
    "edge), soft (more taps on a disk, a smooth edge without grain, of the same width as the game's, or narrower on a finer shadow "
    "map: SHADOW DETAIL), pcss (soft, with contact hardening: a shadow is sharp where it touches what casts it and softer with the "
    "distance from it, as the sun's own shadows are). Legacy auto uses PCSS. Your car's own shadow (CAR SHADOW MAP) is filtered the "
    "same way. The sun's shadows show from 8 to 17 hours in clear weather. Costs graphics card time in the screen's shadowed pixels "
    "(pcss about the same as soft: away from the edges it takes fewer taps). Live; the first time soft or pcss shows, the graphics "
    "card builds its shaders (a short stutter).", rex::Allowed("auto", "game", "soft", "pcss"));

  REX_SETTING(bool, mcla_gpu_shadow_filter_pcf, true, "Diagnostic: how a tap of the soft shadow filter reads the shadow map. On: "
    "it compares the four texels one by one at the receiver's own slope and blends the answers (a true "
    "percentage-closer tap): the shadow edge is smooth, without the grain of one compare of a blended depth. "
    "Off: with the game's own sampler, which compares a depth blended from four texels (what the game's four "
    "taps do): a grainy edge, as the game's. Live.", rex::kDebugOnly);

  REX_SETTING(f64, mcla_gpu_shadow_filter_radius, 1.0, "Diagnostic: how wide the soft shadow filter is, as a multiple of the game's own filter measured in "
    "texels of the shadow map (1: the edge of a shadow takes the same number of shadow map texels, so "
    "the same width as the game's on its own 1280x1280 map, half as wide on high and a third on ultra: "
    "mcla_gpu_shadow_resolution). Live.", rex::kDebugOnly, rex::Range{0.25, 4.0});

  REX_SETTING(f64, mcla_gpu_shadow_filter_sun, 4.0, "Diagnostic: how big the sun is for the contact hardening of pcss, as a multiple of its real angular "
    "radius (0.27 degrees). 1 is the real sun, whose penumbra is narrower than one texel of the shadow map "
    "for anything lower than about 3 metres, so a shadow is sharp everywhere; a larger sun makes the "
    "edge of the shadow of a car or a pole visibly softer with the distance from what casts it (the "
    "width is capped at twice the soft filter's). Live.", rex::kDebugOnly, rex::Range{0.25, 15.0});

  REX_SETTING(i32, mcla_gpu_shadow_filter_taps, 0, "Debug: shadow filter taps, 4 to 32. Zero uses 16. Live.", rex::kDebugOnly, rex::Range{0, 32});

  REX_SETTING(std::string, mcla_gpu_shadow_resolution, "auto", "How fine the sun's shadows can be: the game draws them into four 640x640 maps in one 1280x1280 picture, which limits how sharp "
    "an edge can get. game (the game's own 1280x1280), high (2560x2560), ultra (3840x3840), or legacy auto (High). With SHADOW FILTER "
    "on soft the edge of a shadow is half as wide on high and a third as wide on ultra; with the game's own filter it keeps its width "
    "and gets smoother. Costs a little graphics card time and video memory (about 25 MiB for high, 56 MiB for ultra, and as much "
    "again for the maps being drawn). The sun's shadows show from 8 to 17 hours in clear weather. Live; the first time it changes the "
    "graphics card builds its shaders (a short stutter).", rex::Allowed("auto", "game", "high", "ultra"));

  REX_SETTING(std::string, mcla_gpu_side_mirrors, "on", "Show the street and racers behind you in the side and cabin mirrors. The HUD rear-view widget shares the picture and hides while the cabin mirror is visible. Live.", rex::Allowed("off", "on", "auto", "high", "ultra"));

  REX_SETTING(std::string, mcla_gpu_skip_shaders, "", "Workaround for a driver that dies compiling one particular shader combination: a "
    "comma-separated list of shader identities (the 16 hex digits of the pack's keys). A "
    "guest pipeline that uses any of them is not built, and its draws are treated like those "
    "of a pipeline that failed. Measured on Mesa's dzn (Vulkan over D3D12 in WSL2), which "
    "overflows its stack in vkCreateGraphicsPipelines for the pair b000e9d48f010bd8 + "
    "68387d4a0b431769 (each alone is fine).", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(f64, mcla_gpu_split, -1.0, "TRAILER TOOLKIT: a before/after split in one frame. A position from 0 to 1 across the picture's width: the effects "
    "named by mcla_gpu_split_effects (ambient occlusion, the present's dither) are applied only left of it, and right of "
    "it the picture is drawn without them. -1 is off (the default; nothing changes and nothing costs), 1 is the effect "
    "everywhere. A scene's `split <a>..<b> over <s>` keys write it; a compositor draws the divider line. Live.", rex::kDebugOnly, rex::Range{-1.0, 1.0});

  REX_SETTING(std::string, mcla_gpu_split_effects, "all", "TRAILER TOOLKIT: which effects mcla_gpu_split cuts: ao (ambient occlusion only), dither (the present's dither only) "
    "or all. An effect that is off in its own setting stays off. Used only while mcla_gpu_split is on. Live.", rex::Allowed("all", "ao", "dither"), rex::kDebugOnly);

  REX_SETTING(std::string, mcla_gpu_ssgi, "auto", "Bounce light: the light a lit wall or the ground sends back onto the road, the sides of cars and "
    "the walls beside it, found from the picture, so a red wall tints the pavement by it and a street "
    "lamp's pool lights the wall next to it. It takes the place of part of the sky light the ambient "
    "occlusion darkens. A lit area can get a little brighter only at the strongest strength; a flat surface stays as it "
    "was. Needs ambient occlusion (mcla_gpu_ao) on. off, high (a coarser search: 2 directions and 2 steps "
    "each; half resolution where the occlusion is high too), ultra (3 and 3 at full resolution) or auto (the "
    "default): high on the High class of graphics card (gpu_class.h), off on the others. The pause menu and the "
    "launcher show the same words. A value that is none of these (the low of an older larecomp.toml) is "
    "ignored and the setting runs as auto. Costs graphics card time, "
    "ultra more than high. Also drawn behind the pause menu and in the garage, not on the map. Live.", rex::Allowed("auto", "off", "high", "ultra"));

  REX_SETTING(f64, mcla_gpu_ssgi_clamp, -1.0, "Diagnostic: replaces the level's gain limit of the bounce light (mcla_gpu_ssgi_intensity), 0.05 to 10.2: the "
    "most the bounce may add to a pixel, as a multiple of that pixel's own colour (its largest channel; the hue "
    "stays; a soft limit that only guards a nearly black pixel's noise, so a shadow can gain several times "
    "its own light). The brightest the bounce can make a pixel is set by the cap, not by this. -1: the "
    "level's. Live.", rex::kDebugOnly, rex::Range{-1.0, 10.2});

  REX_SETTING(i32, mcla_gpu_ssgi_far_steps, -1, "Diagnostic: the far ring's samples on each side of each direction, 0 to 7 (0: no ring). -1: by the bounce "
    "light's quality (2 at ultra, 1 at high). Live.", rex::kDebugOnly, rex::Range{-1, 7});

  REX_SETTING(bool, mcla_gpu_ssgi_quarter, true, "Use a quarter-width and quarter-height trace for screen-space bounce light. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_ssgi_half, true, "Diagnostic: above 1080 lines of render height the bounce light (every quality, high and ultra) runs at half the "
    "picture's size, like mcla_gpu_ao_half_above_1080 does the occlusion, and its colour chain takes one of the "
    "colour target's MSAA samples a pixel (the four pixels of a 2x2 block give the texel) instead of all of them: the "
    "bounce light is the lowest frequency signal of the picture (it gathers 5 to 16 metres and is filtered over up to "
    "30 pixels), so the picture is the same to within a thin edge and its passes cost a quarter and the images a "
    "quarter of the memory. 1080 lines and below are as they were. False: the sizes and the chain as before "
    "(mcla_gpu_ssgi_low says the old half size choice). Live; the first frame after the change makes the images again.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_ssgi_fast_gather, true, "Debug: Use the horizon cosine directly and skip radiance work for black samples in screen-space bounce light. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_ssgi_fast_filter_plane, true, "Debug: Calculate the plane distance directly in the screen-space bounce filter. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_ssgi_lights, true, "Diagnostic: the bounce light also takes the light the deferred light pass added in the last frame (neon, headlights, street lamps) as part of the "
    "radiance it gathers, reprojected into this frame with the camera's motion and the depth history, so a wall beside a neon car picks up its colour and a "
    "garage's wall lit by the headlights lights the floor. It needs the bounce light (mcla_gpu_ssgi) on and the extracted screen products "
    "(mcla_gpu_screen_extract). False: the colour chain as it was before, which sees the colour before the light pass only (the A/B). Costs two captures of "
    "the main colour at the bounce light's size (the colour before and after the light pass, only in a frame whose light pass ran) and a few more reads in "
    "the colour chain. Live.", rex::kDebugOnly);

  REX_SETTING(f64, mcla_gpu_ssgi_lights_gain, 1.0, "Diagnostic: how much of the last frame's light (mcla_gpu_ssgi_lights) the bounce light takes as radiance, 0 to 8: 1 the light as it was lit, 0 none "
    "(the bounce light as it was), 2 twice as much. It is held under the same cap as every radiance the bounce takes (mcla_gpu_ssgi_test_clamp), so a "
    "larger gain mostly makes a dim lamp's light count as much as a bright one's. Live.", rex::kDebugOnly, rex::Range{0.0, 8.0});

  REX_SETTING(f64, mcla_gpu_ssgi_lights_floor, 1.3, "Diagnostic: the room the bounce light's lights' share (mcla_gpu_ssgi_lights) has under the cap, as a luma floor in the scene colour's units (a white wall in full sun is about 1.3). At night the radiance cap is its own floor of 0.5, which cut a neon pool or a headlight's wall to a third of a sun-lit white wall before the bounce took it: the lights' share is now held under the larger of that cap and this floor, and by day, where the cap is over it, nothing changes to the bit. 0 is the cap alone (the A/B), the default 1.3 is one white wall in full sun, 4 the most. The colour chain's own cap, the source start and the apply's ceiling keep their floor. Live.", rex::kDebugOnly, rex::Range{0.0, 4.0});

  REX_SETTING(std::string, mcla_gpu_ssgi_intensity, "default", "How strong the bounce light looks: light, default, strong, stronger or strongest. Each is a set of four "
    "numbers: how much of the light the surroundings send back the picture gets, the most it may add to a pixel "
    "(a guard against noise in the dark), how far it looks for lit surfaces (5 to 16 metres, past the ambient "
    "occlusion's own reach), and the brightest light it may bring (never whiter than a white wall in full sun). "
    "The stronger ones lift shadows and the sides of cars more and look farther. Only used while the bounce light "
    "(mcla_gpu_ssgi) is on (the pause menu's BOUNCE LIGHT STRENGTH row). Live.", rex::Allowed("light", "default", "strong", "stronger", "strongest"));

  REX_SETTING(i32, mcla_gpu_ssgi_low, 0, "Diagnostic: what the bounce light's high does (mcla_gpu_ssgi high or auto that comes to high) to be cheaper "
    "than ultra: 0 fewer directions (2 slices and 2 steps each instead of 3 and 3) at the occlusion's own "
    "size, 1 half the picture's size (the occlusion's slices and steps) even where the occlusion is high, 2 "
    "both. The same samples give the occlusion's visibility, so 1 and 2 also make the occlusion's own "
    "picture half resolution while the bounce light is on. Live.", rex::kDebugOnly, rex::Range{0, 2});

  REX_SETTING(bool, mcla_gpu_ssgi_cabin_samples, false, "Debug: match the screen-space bounce colour resolve to depth and use level zero taps on the player's cockpit surfaces. Live.", rex::kDebugOnly);

  REX_SETTING(f64, mcla_gpu_ssgi_radius, 1.0, "Diagnostic: how far the bounce light's NEAR samples look, as a multiple of the ambient occlusion's radius "
    "(mcla_gpu_ao_intensity); the same samples give the occlusion's visibility, so a change moves that too. 1: the "
    "occlusion's own. (The far ring that reaches past them is mcla_gpu_ssgi_reach.) Live.", rex::kDebugOnly, rex::Range{0.5, 3.0});

  REX_SETTING(f64, mcla_gpu_ssgi_reach, -1.0, "Diagnostic: replaces the level's reach of the bounce light (mcla_gpu_ssgi_intensity), 0 to 16 metres: a "
    "second ring of samples from the occlusion's radius out to this, into what the near samples left open (the "
    "occlusion's own look does not change). 0: no ring. -1: the level's. Live.", rex::kDebugOnly, rex::Range{-1.0, 16.0});

  REX_SETTING(f64, mcla_gpu_ssgi_strength, -1.0, "Diagnostic: replaces the level's strength of the bounce light (mcla_gpu_ssgi_intensity), 0 to 12: how much of "
    "the bounce light the picture gets (1: all that the surroundings send back by the picture's own colours; 0 "
    "runs the passes and adds nothing). -1: the level's. Live.", rex::kDebugOnly, rex::Range{-1.0, 12.0});

  REX_SETTING(bool, mcla_gpu_ssgi_test, false, "Diagnostic: the debug override of the bounce light (mcla_gpu_ssgi): forces its passes on, at the "
    "occlusion's own quality and whatever mcla_gpu_ssgi says (only while mcla_gpu_ao is not off). The "
    "scene colour at the occlusion's trigger is kept in a chain of images and the occlusion's main "
    "pass becomes a visibility bitmask that also finds what colour the blockers of each pixel's sky "
    "light are, then accumulated over frames and filtered. The occlusion's own look stays (its "
    "visibility now comes from the bitmask); the bounce is added to the picture as the setting adds it "
    "(mcla_gpu_ssgi_strength 0: not added), or shown by mcla_gpu_ssgi_test_view. Costs about as much "
    "as the occlusion again. Live.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_ssgi_test_atrous, 2, "Diagnostic: the iterations of the a-trous filter that takes the noise out of the bounce light after the "
    "history, for a picture of 720 lines, 0 to 3 (0: none; each iteration reaches twice as far: 5x5, 9x9, 17x17 "
    "pixels, and stops at depth edges and corners). A bigger picture gets one more for each doubling of its "
    "height (3 at 1080 and 1440 lines, 4 at 2160, at most 5), so the filter reaches as much of the picture; "
    "mcla_gpu_ao_stable false keeps this number at every size. The history itself is never filtered. Live.", rex::kDebugOnly, rex::Range{0, 3});

  REX_SETTING(f64, mcla_gpu_ssgi_test_clamp, -1.0, "Diagnostic: replaces the level's cap (mcla_gpu_ssgi_intensity), 0.25 to 15.75: the brightest radiance a "
    "sample of the scene colour may carry into the bounce, and the ceiling the bounce may fill a pixel up to, as a "
    "multiple of the frame's ambient plus sun light (never under 0.5): a street lamp, neon or the sun's disc is a "
    "source, not a surface that bounces light, and may light its neighbours no whiter than a white wall in full "
    "sun. -1: the level's. Live.", rex::kDebugOnly, rex::Range{-1.0, 15.75});

  REX_SETTING(f64, mcla_gpu_ssgi_test_facing, 1.0, "Diagnostic: how much a sample's surface must face the pixel to light it, 0 to 1: 0 takes every "
    "surface to face the pixel, 1 weighs each by the slope of its depth along the slice (a roof seen "
    "from the ground, a wall seen from behind: nothing). Costs one more depth read per lit sector. "
    "Live.", rex::kDebugOnly, rex::Range{0.0, 1.0});

  REX_SETTING(i32, mcla_gpu_ssgi_test_history, 16, "Diagnostic: how many frames the bounce light test averages the bounce over, 2 to 64 (the "
    "occlusion's own visibility keeps mcla_gpu_ao_history). The bounce is found again in the last frame "
    "by the camera's and the vehicles' motion and kept only where it is the same surface; more frames is "
    "smoother and slower to follow a light that changed, fewer is noisier. Live.", rex::kDebugOnly, rex::Range{2, 64});

  REX_SETTING(f64, mcla_gpu_ssgi_test_history_clamp, 2.0, "Diagnostic: how far the bounce's history may be from this frame's 3x3 neighbourhood of the bounce, in "
    "standard deviations of that neighbourhood (never under 5% of its mean, and 15% of the history's own value "
    "wider on each side): the history is cut to that box. Narrow follows a changed light at once and keeps more "
    "noise (the first version, 1.25 with no share of the history, made the accumulated bounce 2.5 to 3.5 times as "
    "noisy); wide keeps the history longer and leaves a ghost of a car that went by. Live.", rex::kDebugOnly, rex::Range{0.25, 8.0});

  REX_SETTING(f64, mcla_gpu_ssgi_test_thickness, -1.0, "Diagnostic: how thick surfaces are assumed to be for bounce light, in the game's world units "
    "(about metres): a sample blocks the directions between its front and its back, the back being "
    "this far behind the front along the view ray. 0: solid, a sample blocks everything below its "
    "horizon (the solid horizon search, to within 1/32). -1: the strength level's value. The occlusion's thickness is separate. Live.", rex::kDebugOnly, rex::Range{-1.0, 4.0});

  REX_SETTING(i32, mcla_gpu_ssgi_test_view, 0, "Diagnostic: shows a stage of the bounce light test as a picture instead of the scene colour "
    "(only while mcla_gpu_ssgi_test is on, and instead of the other debug views): 1 the bounce light "
    "the main pass found (one frame, noisy), 2 the scene colour chain's level 0 (the colour the "
    "blockers are taken from: averaged over the samples, capped), 3 its level 1, 4 its level 2, 5 the "
    "bounce light cleaned by a 5x5 mean, 6 the visibility the bitmask found (one frame, noisy: the "
    "occlusion's own view 2 shows it after the denoise and the history), 7 the bounce light after the "
    "accumulation over frames (the history), 8 the bounce light after the a-trous filter too (what the "
    "picture's bounce will be made of), 9 how much of the history each pixel kept (white: all it can, "
    "black: none, so it is new, a vehicle whose own motion is not known, or has no history yet). Shown at "
    "0.3 of its value times mcla_gpu_ssgi_test_view_gain (view 9 at full white). 0: off. Live.", rex::kDebugOnly, rex::Range{0, 9});

  REX_SETTING(f64, mcla_gpu_ssgi_test_view_gain, 1.0, "Diagnostic: the brightness of mcla_gpu_ssgi_test_view's picture, 0.1 to 16 times. Live.", rex::kDebugOnly, rex::Range{0.1, 16.0});

  REX_SETTING(i32, mcla_gpu_ssgi_view, 0, "Diagnostic: shows a stage of the bounce light's apply as a picture instead of applying it (only "
    "while the bounce light is on, and instead of the occlusion's and the contact shadows' views; the "
    "test's own views come first): 1 the factor the picture is multiplied by, in colour (the "
    "occlusion's plus the bounce), 2 the bounce each pixel gets (four times as bright as the others), "
    "3 the albedo estimate (the colour over the light the game's constants say fell on it, up to 1), "
    "4 that light, 5 how much of the colour is a surface (black: a source of light, which gets no "
    "bounce), 6 the change of the picture against the game's own (grey: none; lighter: brighter; "
    "darker). Shown at 0.3 of the value, except 6. 0: off. Live.", rex::kDebugOnly, rex::Range{0, 6});

  REX_SETTING(std::string, mcla_gpu_sun_shafts, "auto", "Sun shafts: a low sun behind trees and buildings streams light across the scene, as light "
    "through a haze. They show at dawn and dusk (strongest between 2.5 and 27 degrees of sun "
    "height, none by day above 45 degrees, none at night or in rain) and only while the sun is on "
    "the screen or not far beyond its edge. The value is how strong they are: off is the game's own "
    "picture, then light, default, strong, stronger and strongest (1x to 5x the built-in strength; default is 2x). "
    "auto (the default) is default on a discrete graphics card and off on an integrated one (a "
    "handheld, or the iGPU of a desktop CPU). The ray quality follows the card by itself. low and high "
    "are values of an older version and mean default. Costs graphics card time only while they show. Live.", rex::Allowed("auto", "off", "light", "default", "strong", "stronger", "strongest", "low", "high"));

  REX_SETTING(bool, mcla_gpu_sun_shafts_cap, true, "Diagnostic: cap the sun shafts at their 1080p working resolution, keeping the picture shape. Off scales the working images with the picture. Live.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_sun_shafts_census, 0, "Diagnostic: every Nth guest frame (and the first three frames with the main view), one log "
    "line of what the sun shafts did: the sun's height and where it is in the picture, the "
    "fades, what became of the frame's two points. 0: off. Live.", rex::kDebugOnly, rex::Range{0, 100000});

  REX_SETTING(f64, mcla_gpu_sun_shafts_density, 0.9, "Diagnostic: how much of the way to the sun each ray of the sun shafts covers, 0.3 to 1 "
    "(1: all of it). Longer rays are longer streaks; shorter ones stay near the sun. Live.", rex::kDebugOnly, rex::Range{0.3, 1.0});

  REX_SETTING(bool, mcla_gpu_sun_shafts_early, false, "Diagnostic: adds the sun shafts at the game's mid-scene depth copy, before the fog and the "
    "particles, instead of at the game's copy of the main colour after them (the fog then covers "
    "them), to compare the two. Without it the shafts go in at that copy and fall back to the "
    "mid-scene point by themselves when no such copy comes. Live.", rex::kDebugOnly);

  REX_SETTING(f64, mcla_gpu_sun_shafts_intensity, 1.0, "Diagnostic: a fine multiplier on the strength mcla_gpu_sun_shafts gives the sun shafts (1 is "
    "the level as it is). Live.", rex::kDebugOnly, rex::Range{0.0, 8.0});

  REX_SETTING(f64, mcla_gpu_sun_shafts_sky_depth, 1e-5, "Diagnostic: the stored depth (1 near, 0 far) at or under which a pixel is sky for the sun "
    "shafts. The sky is drawn at the far end, 0; raise it if the shafts find no sky. Live.", rex::kDebugOnly, rex::Range{0.0, 0.01});

  REX_SETTING(i32, mcla_gpu_sun_shafts_steps, 0, "Diagnostic: a positive count uses the legacy sun shafts march (8 to 128 taps) for comparison. Zero uses the fixed iterated blur. Live.", rex::kDebugOnly, rex::Range{0, 128});

  REX_SETTING(f64, mcla_gpu_sun_shafts_threshold, 0.5, "Diagnostic: the brightness (the scene's linear light, 1 is white) the sky must pass to light "
    "the sun shafts; what is under it does not shine. Lower lets more of the sky shine. Live.", rex::kDebugOnly, rex::Range{0.0, 4.0});

  REX_SETTING(i32, mcla_gpu_sun_shafts_view, 0, "Diagnostic: shows a stage of the sun shafts instead of adding them (only while they are on "
    "and the sun gives shafts): 1 the sky image the rays march over, 2 the blurred image, 3 the "
    "added light alone. 0: off. Live.", rex::kDebugOnly, rex::Range{0, 3});

  REX_SETTING(std::string, mcla_gpu_clouds, "off", "Volumetric clouds: 3D clouds over the game's sky that follow its weather and light. low marches them at a quarter of the render size and leaves them out of the car reflections, balanced at half, high at full. Costs GPU time, more at each step. Live.", rex::Allowed("off", "low", "balanced", "high"));

  REX_SETTING(bool, mcla_gpu_pbr_sky, false, "Physically based sky: tints the game's sky gradient by how air and haze scatter sunlight, kept close to the game's own colors for the hour. Costs some GPU time. Live.");

  REX_SETTING(std::string, mcla_gpu_volumetrics, "auto", "Volumetric light: beams of light under the street lamps and the cars' headlights, a haze that light shows in, and the sun's "
    "shafts between trees and buildings (through the game's own shadow cascades). It is a camera aligned volume lit by compute passes "
    "and added to the scene once, so it costs the same whatever is on screen: medium, high or ultra grow the volume and the number of "
    "lamps and headlights it lights. off is the game's own picture (its fog, and in rain its cone meshes under the lamps). Legacy "
    "auto uses Medium. Nothing is added by day in clear weather with no light on. Live.", rex::Allowed("auto", "off", "medium", "high", "ultra"));

  REX_SETTING(i32, mcla_gpu_vol_census, 0, "Diagnostic: every Nth guest frame (and the first three frames with the main view), one log line of what the "
    "volumetric light did: what became of the frame, the collector's atlas, the fog quad's colour. 0: off. Live.", rex::kDebugOnly, rex::Range{0, 100000});

  REX_SETTING(bool, mcla_gpu_vol_keep_cones, false, "Diagnostic: draws the game's own cone meshes under the lamps (xrage_spotlightfog, in rain) as well as the "
    "volumetric light, to compare the two. Without it the cones are not drawn in a frame the volume was made. Live.", rex::kDebugOnly);

  REX_SETTING(f64, mcla_gpu_vol_density, 1.0, "Diagnostic: a multiplier on the haze's thickness the volumetric light uses (the look's own: 0.0012 per metre in a clear night, "
    "0.008 in rain, 0.010 in fog; 1: as the look has it). Live.", rex::kDebugOnly, rex::Range{0.0, 50.0});

  REX_SETTING(f64, mcla_gpu_vol_ground_height, 40.0, "Diagnostic: a multiplier on the scale height of the thicker haze above the ground in the volumetric light (40: as the look has it, 0: no "
    "ground layer). Live.", rex::kDebugOnly, rex::Range{0.0, 500.0});

  REX_SETTING(f64, mcla_gpu_vol_ground_strength, 1.0, "Diagnostic: a multiplier on how much thicker the look makes the haze at the ground than high above it (1: as the look has it, 0: "
    "none). Live.", rex::kDebugOnly, rex::Range{0.0, 20.0});

  REX_SETTING(f64, mcla_gpu_vol_noise, 0.35, "Diagnostic: how much the haze's thickness varies from place to place in the volumetric light (0: even, 1: "
    "patches of clear air). Live.", rex::kDebugOnly, rex::Range{0.0, 1.0});

  REX_SETTING(f64, mcla_gpu_vol_wind, 2.0, "Diagnostic: how fast, in metres a second, the haze's patches drift in the volumetric light. Live.", rex::kDebugOnly, rex::Range{0.0, 50.0});

  REX_SETTING(f64, mcla_gpu_vol_g_sun, 0.6, "Diagnostic: a multiplier on how strongly the look makes the haze scatter the sun forward (0.6: as the look has it; the look's value is 0.6 to 0.72, 0: evenly, toward 0.95: only toward the camera when "
    "looking at the sun). Live.", rex::kDebugOnly, rex::Range{0.0, 0.95});

  REX_SETTING(f64, mcla_gpu_vol_g_lamp, 0.25, "Diagnostic: a multiplier on how strongly the look makes the haze scatter a street lamp's light forward (0.25: as the look has it). Live.", rex::kDebugOnly, rex::Range{0.0, 0.95});

  REX_SETTING(f64, mcla_gpu_vol_g_head, 0.6, "Diagnostic: a multiplier on how strongly the look makes the haze scatter a car's headlight forward (0.6: as the look has it; oncoming lights glare in fog). Live.", rex::kDebugOnly, rex::Range{0.0, 0.95});

  REX_SETTING(f64, mcla_gpu_vol_lamp_strength, 1.0, "Diagnostic: a multiplier on the street lamps' light in the volumetric light. Live.", rex::kDebugOnly, rex::Range{0.0, 50.0});

  REX_SETTING(f64, mcla_gpu_vol_head_strength, 1.0, "Diagnostic: a multiplier on the cars' headlights' light in the volumetric light. Live.", rex::kDebugOnly, rex::Range{0.0, 50.0});

  REX_SETTING(std::string, mcla_gpu_vol_rain_scatter, "off", "Diagnostic: halve the rain contribution to volumetric headlight scatter. Live.", rex::kDebugOnly, rex::Allowed("off", "on"));

  REX_SETTING(f64, mcla_gpu_vol_sun_strength, 1.0, "Diagnostic: a multiplier on the sun's light in the volumetric light. Live.", rex::kDebugOnly, rex::Range{0.0, 50.0});

  REX_SETTING(f64, mcla_gpu_vol_extinction, 0.25, "Diagnostic: a multiplier on how much of the haze's own dimming the volumetric light applies to the picture (0.25: as the look has it; 0: it only adds "
    "light, 1: the full physical amount; the game's own fog dims the distance already). Live.", rex::kDebugOnly, rex::Range{0.0, 1.0});

  REX_SETTING(f64, mcla_gpu_vol_far, 0.0, "Diagnostic: how far in metres the volumetric light reaches (30 to the level's own, 120 on medium and 160 on "
    "high and ultra). 0: the level's. Live.", rex::kDebugOnly, rex::Range{0.0, 1000.0});

  REX_SETTING(bool, mcla_gpu_atmosphere_merge, true, "Use one blend when volumetric light and sun shafts share a scene target. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_atmosphere_menu_views, true, "Apply volumetric light in pause, photo mode and the garage. Allow the world light to place sun shafts in pause and photo mode. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_vol_amortize, true, "Reuse alternating froxel samples, cull lamps per tile, and integrate in the same pass. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_vol_history_medium, false, "Enable froxel history on Medium for comparison with Ultra. Live.", rex::kDebugOnly);

  REX_SETTING(f64, mcla_gpu_vol_near, 0.5, "Start of the volumetric grid in metres. A higher start uses fewer depth slices. Live.", rex::kDebugOnly, rex::Range{0.5, 2.0});

  REX_SETTING(bool, mcla_gpu_vol_temporal, true, "Reproject volumetric lighting history. Off updates every froxel each frame. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_vol_early, false, "Diagnostic: adds the volumetric light at the game's mid-scene depth copy, before the fog and the particles, "
    "instead of at the game's copy of the main colour after them, to compare the two. Without it the light goes in "
    "at that copy and falls back to the mid-scene point by itself when no such copy comes. Live.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_vol_test, 0, "Diagnostic: adds a test light to the volumetric light, where the camera looks, to see its beams without the game's own "
    "lights: 1 a street lamp 8 m ahead and 4.5 m up (the game's street lamps are then not read), 2 a headlight (the rig's "
    "headlights are then not read), 3 both. A test light also keeps the haze at least 0.004 thick. 0: none. Live.", rex::kDebugOnly, rex::Range{0, 3});

  REX_SETTING(i32, mcla_gpu_vol_inputs, 3, "Diagnostic: which of the game's lights the volumetric light reads: 1 the street lamps (the game's per-frame lamp list), "
    "2 the cars' headlights (the headlight rig's lights and, where the shadow maps run, their shadows), 3 both (the default), "
    "0 neither. A bit that mcla_gpu_vol_test uses for a test light is left to the test light. Live.", rex::kDebugOnly, rex::Range{0, 3});

  REX_SETTING(i32, mcla_gpu_vol_lamp_limit, 0, "Diagnostic: at most this many of the game's street lamps are put in the volumetric light (the brightest in view are "
    "kept, with hysteresis); 0: as many as the level reads (12 on medium, 32 on high, 48 on ultra). Live.", rex::kDebugOnly, rex::Range{0, 48});

  REX_SETTING(bool, mcla_gpu_vol_stable, true, "Diagnostic: keeps the volumetric light steady in motion: a street lamp's glow is averaged over each slice of the "
    "light's grid instead of sampled once at a random place in it (so it no longer pulses as the camera moves and the history no longer has "
    "noise to average), a pixel at an edge of depth looks the light up at every sample of the picture's anti-aliasing instead of the first, "
    "the history's weight follows time, not the frame count, the lamps fade in a real 0.35 s whatever the frame rate, a shadowed headlight takes three taps of its "
    "shadow map along each cell of the grid, the history's beam follows a car's headlights where they moved, and a frame whose camera is not known takes the previous one moved on by its "
    "last step. False: the first version. Live.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_vol_view, 0, "Diagnostic: 1 shows only the light the volumetric light adds, in place of the picture (to see or measure how steady "
    "it is), 2 the same eight times brighter, 3 thirty-two times brighter (for the faint headlights), 0 the picture. The bloom and the tone map still follow it. Live.", rex::kDebugOnly, rex::Range{0, 3});

  REX_SETTING(i32, mcla_gpu_lights_census, 0, "Diagnostic (light collection): every guest frame the light manager collects the headlight rig's lights, the "
    "headlight shadow maps and the volumetric light's street lamps into one frame of lights, checks it against what the lit shaders' headlight block and the volumetric "
    "light's inputs hold, and uploads it; nothing reads it, so the picture does not change. Every Nth guest frame one log line says what was collected and how many "
    "checks found a difference. 0: off (the manager is not called). Live.", rex::kDebugOnly, rex::Range{0, 100000});

  REX_SETTING(bool, mcla_gpu_local_lights, false, "Diagnostic (the deferred local light pass, off by default): at the game's mid-scene depth copy, after the ambient occlusion, one draw per light adds "
    "the light to the main colour from the G-buffer's normal, albedo and lit weight and the depth, in the city's units (a lamp here is a lamp of the game's own light grid: "
    "mcla_gpu_local_lights_ab holds one lamp through both to compare them). While it is on the main view's draws also write the G-buffer's normal and albedo (a small cost, paid only then). "
    "Which lights it adds is mcla_gpu_local_lights_sources and mcla_gpu_local_lights_ab; with both at 0 it adds none. Not in the 4x views behind the pause menu and the map, nor in a cutscene. Live.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_local_lights_sources, 0, "Diagnostic (the deferred local light pass): which lights it adds besides the lamps mcla_gpu_local_lights_ab hands it. A sum: 1 the lights of the frame that add surface light and "
    "that the game's own shaders do not already light with (today the cars' headlights, which the forward headlight stage lights as well: the two add, so use it with HEADLIGHTS off), "
    "2 a test lamp 8 m ahead of the camera and 4.5 m up, 4 the police light bars (the game's own flash), 8 the headlights of the cars the forward headlight stage does not light, "
    "16 the cars' brake, tail, turn and reverse lamps, 32 the lamps of a mod's lights.bin that the game's grid is not lighting (the camera is outside the mod's rectangle). The cars' and mods' classes "
    "have a budget each that grows with the LIGHT SHADOWS level, 32 lights in all. 0: only the A/B's lamps. Live.", rex::kDebugOnly, rex::Range{0, 63});

  REX_SETTING(i32, mcla_gpu_local_lights_ab, 0, "Diagnostic (the lamp A/B of the deferred local light pass): what happens to the lamps of a mod's lights.bin (mod_lights.cpp; while the camera is over the mod's rectangle the game lights the scene "
    "with that lamp set alone). 0: the game's own light grid lights them (A). 2: the grid is built with them off and the local light pass adds the same lamps (B; needs mcla_gpu_local_lights). "
    "1: neither (the control: A and B each minus the control are the lamp's own light in each path). Read when the city's lights are loaded: it applies at the next start.", rex::kDebugOnly, rex::kRequiresRestart, rex::Range{0, 2});

  REX_SETTING(f64, mcla_gpu_local_lights_gain, 1.0, "Diagnostic (the deferred local light pass): a multiplier on the light the pass adds (1: the game's units as read: the lamp's colour times the night light intensity and the height factor of the lit "
    "shaders). The lamp A/B says whether 1 is right. Live.", rex::kDebugOnly, rex::Range{0.0, 16.0});

  REX_SETTING(f64, mcla_gpu_local_lights_car_gain, 1.0, "Diagnostic (the deferred local light pass): a multiplier on the look of the cars' lights it adds (the police light bars, the head lamps of the cars the forward headlight stage does not light, "
    "the brake, tail, turn and reverse lamps). Their colours and strengths are looks set by eye, not the game's units: this turns them up or down without a build. Live.", rex::kDebugOnly, rex::Range{0.0, 16.0});

  REX_SETTING(f64, mcla_gpu_neon_light_gain, 1.0, "Diagnostic (a car's neon underglow in the deferred local light pass): a multiplier on the neon's light. 1 is the tuned underglow: the game's neon colour as a hue, its pulse and "
    "fade as a strength, a radiant intensity of about 2.3 street lamps at 1 m facing the tube, fading to nothing at the reach; 0 puts the light out, 2 is twice as strong. Live.", rex::kDebugOnly, rex::Range{0.0, 4.0});
  REX_SETTING(f64, mcla_gpu_neon_light_reach, 1.0, "Diagnostic (a car's neon underglow in the deferred local light pass): a scale on how far the neon's light reaches (1: 5 / 5.5 / 6 m by the LIGHT SHADOWS level; the light fades "
    "smoothly to nothing there, and the pass's reach test, its draw rectangle and its culling use the same distance). The pictures' softer and stronger arms use 0.8 and 1.3. Live.", rex::kDebugOnly, rex::Range{0.25, 2.0});
  REX_SETTING(bool, mcla_gpu_neon_light_tuned, true, "Diagnostic (a car's neon underglow in the deferred local light pass): on (the default) the light is the retuned one (the game's colour as a hue and a strength, a "
    "smooth falloff, a few metres of reach); off is the look before the retune (the game's HDR colour as the light, a plateau law and a hard cut at 6 / 7 / 8 m). Live.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_local_lights_cost_off, 0, "Diagnostic (the cost of the deferred local light pass): a sum of the savings to switch OFF so that the pass runs as it did before them. "
    "1 the reach test before the planes are read (the pixel shader asks the depth whether any light of the draw reaches the pixel, and leaves the pixels none reaches without reading the G-buffer's three planes), "
    "2 one draw for a car's neon tube (its two to four lights are summed in the shader: one pass over the picture where there were one for each light), "
    "4 the cap of the neon contact term's reads (a pixel of a tube of three or four lights marches the depth for the two strongest lights only, the others take the nearest one's answer: up to 10 depth reads a vehicle pixel where each light marching for itself made up to 20). "
    "0, the default: all on. The picture is the same either way up to the rounding of the half float colour target for the first two (they leave out only what adds nothing). The third moves a few percent of the light of a vehicle pixel the contact term shuts partly. Only the graphics card time differs otherwise. Live.", rex::kDebugOnly, rex::Range{0, 7});

  REX_SETTING(bool, mcla_gpu_light_composite, true, "Combine smooth local lights and indirect lighting in one pass. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_local_lights_depth_bound, true, "Debug: reject pixels beyond the reach of every light in a deferred draw before reconstructing their world positions. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_local_lights_reach_mask, true, "Debug: Reuse per-light reach tests in grouped deferred light draws. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_local_lights_sphere_scissor, true, "Debug: use tighter screen bounds for deferred local lights. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_pbr, true, "Use physically based shading for added lights, reflections and indirect lighting. Applies live.");

  REX_SETTING(bool, mcla_gpu_neon_contact, true, "Diagnostic (a car's neon underglow in the deferred local light pass): on (the default) a neon light is shut out of the car's own panels on a vehicle pixel: the light's way to the pixel is looked up in the picture's own depth for 0.8 m and a point behind a visible surface by a shell's thickness is inside something, so the vents, the lip, the cabin and the wheels' dish that face the light through a body get none of it. "
    "Off: the law's N.L alone (the neon shows through the other car's panels). Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_neon_cabin_rule_off, false, "Lets a car's underglow reach its own cabin. Live.", rex::kDebugOnly);
  REX_SETTING(i32, mcla_gpu_lamp_shadows, -1, "Diagnostic (the street lamps' shadows): the nearest street lamps get a shadow from the shadow atlas (cars, poles and people on the road under them), drawn by the deferred local light pass "
    "at the mid-scene depth copy with the same lookup as the headlights'. -1 (the default): they follow the LIGHT SHADOWS row - while the deferred local light pass runs for anything else (mcla_gpu_local_lights on, or "
    "mcla_gpu_headlight_pass pass or both) and LIGHT SHADOWS is not off, the lamps have a shadow, how many by its level (medium 2, high 4, ultra 8; Auto: Low off, Mid medium, High ultra). 0: none. 1: on whatever "
    "the pass's own settings say (the pass runs for the lamps). The shadow replay records into the shared atlas while it is on. Live. See mcla_gpu_lamp_shadows_mode for how the pass uses the shadow.", rex::kDebugOnly, rex::Range{-1, 1});

  REX_SETTING(i32, mcla_gpu_lamp_shadows_mode, 0, "Diagnostic (the street lamps' shadows): how the deferred local light pass uses a lamp's shadow. 0 (the default): subtract - the game's own light grid still lights the lamp and the pass takes the "
    "shadowed share of that light away (the lamp's light as the grid has it, times one minus the visibility), for every surface the G-buffer holds, cars and people included. 1: own - the lamp is not in "
    "the grid (the lamp A/B's mod lamps) and the pass adds its light times the visibility. Live.", rex::kDebugOnly, rex::Range{0, 1});

  REX_SETTING(i32, mcla_gpu_lamp_shadows_view, 0, "Diagnostic (the street lamps' shadows): what the deferred local light pass draws for a shadowed street lamp instead of its light. 0 (the default): the light. 1: the shadow itself as a picture, red "
    "where the lamp's shadow takes light and green where it is lit. 2: a colour for each lamp's row of the shadow table (brighter in the shadow), which shows the pick and its hysteresis. 3: the lamp's whole light is taken away whatever the shadow (the units check: the pool must go to the ambient and no pixel may go negative). Live.", rex::kDebugOnly, rex::Range{0, 3});

  REX_SETTING(i32, mcla_gpu_lamp_shadows_lamps, 0, "Diagnostic (the street lamps' shadows): how many lamps have a shadow at once. 0 (the default): the LIGHT SHADOWS level's number. A number from 1 to 10: that many (with a spare tile for a lamp whose "
    "shadow fades out). -1: no lamp (the headlights keep their views). Live.", rex::kDebugOnly, rex::Range{-1, 10});

  REX_SETTING(i32, mcla_gpu_lamp_shadows_cache, 1, "Diagnostic (the street lamps' shadows): 1 (the default) gives each lamp two tiles, a static one for the world that does not move (drawn when the lamp takes its tile and added to, kept) and a live one "
    "for the cars and people (drawn every frame), which costs one more tile of video memory a lamp and saves the world's draws. 0: one tile a lamp, everything drawn every frame. Live.", rex::kDebugOnly, rex::Range{0, 1});

  REX_SETTING(bool, mcla_gpu_gi_bounce_headlights, true, "Diagnostic (the ray traced bounce light's emitters, the A/B of one source group): on (the default) the light of the frame's surface lights (the headlight rig's lights of the cars it lights) and the head lamps of the cars it does not also bounces: what a ray of the RT bounce light hits (the probe field's rays for the lights that stand still, the per-pixel pass's for all of them, the reflections' city hits) is lit by it, by the same laws and units as the deferred light pass lights the picture with. Off: this group is not gathered and does not bounce through ray tracing. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_gi_bounce_neon, true, "Diagnostic (the ray traced bounce light's emitters, the A/B of one source group): on (the default) the light of the cars' neon underglow tubes (it also needs NEON LIGHT on, which is what makes the game's neon table fill) also bounces: what a ray of the RT bounce light hits (the probe field's rays for the lights that stand still, the per-pixel pass's for all of them, the reflections' city hits) is lit by it, by the same laws and units as the deferred light pass lights the picture with. Off: this group is not gathered and does not bounce through ray tracing. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_gi_bounce_rear, true, "Diagnostic (the ray traced bounce light's emitters, the A/B of one source group): on (the default) the light of the cars' brake, tail, turn signal and reverse lamps also bounces: what a ray of the RT bounce light hits (the probe field's rays for the lights that stand still, the per-pixel pass's for all of them, the reflections' city hits) is lit by it, by the same laws and units as the deferred light pass lights the picture with. Off: this group is not gathered and does not bounce through ray tracing. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_gi_bounce_other, true, "Diagnostic (the ray traced bounce light's emitters, the A/B of one source group): on (the default) the light of the police light bars and the mods' lamps outside their grid also bounces: what a ray of the RT bounce light hits (the probe field's rays for the lights that stand still, the per-pixel pass's for all of them, the reflections' city hits) is lit by it, by the same laws and units as the deferred light pass lights the picture with. Off: this group is not gathered and does not bounce through ray tracing. Live.", rex::kDebugOnly);

  REX_SETTING(std::string, mcla_gpu_headlight_pass, "forward", "Diagnostic (the forward headlight stage against the deferred local light pass): which of the two lights the cars' headlights. forward (the default): the lit shaders' headlight variant lights, as the game has always had it. "
    "pass: the deferred local light pass lights the headlights of the same cars with their shadows from the atlas (it also reaches the lit shaders the variant leaves out, the cars' paint and the pedestrians; needs the G-buffer's planes, which it asks for while HEADLIGHTS is on, and runs whatever mcla_gpu_local_lights says), and the variant stays only on the draws the pass does not light (mcla_gpu_headlight_pass_keep_forward). "
    "both: the variant lights and the pass adds the same lights again (the sum of the two: for the difference pictures). HEADLIGHTS (mcla_gpu_headlights) stays the master of both. Live.", rex::kDebugOnly, rex::Allowed("forward", "pass", "both"));

  REX_SETTING(bool, mcla_gpu_headlight_pass_keep_forward, true, "Diagnostic (the forward headlight stage against the deferred local light pass, headlight route comparison): in the route pass the lit shaders' headlight variant stays on the draws the deferred pass does not light "
    "(the neon, the store sign and the lamp glass, which the pass skips as emissive; a draw the G-buffer does not carry, such as a pipeline still being made or a view that is not the main one; a draw that clears the planes), so what is "
    "in the beam is not left dark; the draws the pass does light drop it, so a pixel is lit once. Off: the route pass takes the variant away from every draw, as the first version did (what the pass does not light gets no headlight). No "
    "effect in the routes forward and both. Live.", rex::kDebugOnly);

  REX_SETTING(std::string, mcla_gpu_light_pick, "unified", "Diagnostic (light selection): how the lights are picked. unified (the default): the headlight rig's four lights and the "
    "cars that get shadow views are picked by one rule (how much of a beam is in the view, the distance, a place kept by the one that holds it), with every "
    "fade, linger and coast counted in seconds of the scene clock, so that a light fades in the same time at 30, 60 and 144 frames a second. legacy: the "
    "first code of the two pickers (frames counted at the game's pace), to compare with: at 60 frames a second the two pick the same lights with the same "
    "weights. Live.", rex::kDebugOnly, rex::Allowed("unified", "legacy"));

  REX_SETTING(std::string, mcla_gpu_light_pick_record, "", "Diagnostic (light selection): a file path. With it, the headlight rig writes every guest frame's inputs of its tracker "
    "(the cars its lens draws showed, the camera's view) to <path>.rig.txt and the headlight shadow replay writes the inputs of its pick of cars (the rig's lights, the cap, the context) to "
    "<path>.views.txt, in the text format of light_pick_record.h, for the unit test light_pick_test to replay through both pickers. Empty: nothing is written. Live; "
    "changing the path starts new files.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_gpu_light_frame, 0, "Diagnostic (light data sources): which consumers read the light manager's frame of lights instead of their own producer. "
    "A bit mask: 1 the lit shaders' headlight block, 2 the volumetric light's street lamps, headlights and shadow views, 4 the lights the headlight shadow maps pick cars "
    "and make views from; 7 all three; 8 the headlight shadow maps are recorded into the one shared shadow atlas (its layout, clear, the one barrier for the pixel and compute readers, memory fitted to the video memory budget) and the frame's shadow views are read from its published form by light id; 15 all four. 0 (the default): every consumer reads its own producer, as before. The data a flipped "
    "consumer gets is byte for byte what its own producer made (mcla_gpu_lights_census checks it every frame while it is on, and says so in its line), so the picture "
    "does not change. Live.", rex::kDebugOnly, rex::Range{0, 15});

  REX_SETTING(bool, mcla_gpu_sync_builds, false, "Trailer toolkit (pipeline compilation): while on, nothing is left out for a pipeline "
    "that is still being made. A draw whose pipeline a builder thread has not finished (\"skipped [pipeline pending "
    "...]\" in the scene lines), and the second draws of the HDR scene and the upscaler masks, wait for it on the "
    "render thread instead, so no frame of a recording misses an object. The frames that make a new pipeline are "
    "slow while it is on. The log counts the waits and their time (\"[gpu] capture sync\"). Capture mode turns the "
    "same switch on by itself while it records. Off: as before. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_temporal_jitter_hold, true, "Diagnostic: hold the temporal upscalers' sub-pixel jitter at zero while the history restarts in every frame (a "
    "camera the cut rule or the game's previous-matrix test cannot follow): a frame resolved from one frame is "
    "steadier unjittered. Off: the jitter goes on as before. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_texture_decode_selftest, false, "Test only: at start-up, decodes a few thousand random texture levels (every block size, "
    "endian, tiled and linear, packed-tail offsets, DXT decompression) with the fast decoder and "
    "with the plain per-block one, and logs whether every byte matched.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(i32, mcla_gpu_texture_decode_threads, -1, "Threads that decode the textures of the draws queued behind the one the renderer is on "
    "(untile, byte swap), so a burst of new textures as the game streams in the next stretch of "
    "road does not stall the render thread. -1: one thread per 4 logical processors, up to 3, none "
    "below 4 processors. 0: the render thread decodes every texture itself, when its draw needs "
    "it. The threads run below the game's.", rex::kDebugOnly, rex::Range{-1, 8}, rex::kRequiresRestart);

  REX_SETTING(std::string, mcla_gpu_cpu_decompress, "off", "For a graphics card that draws block-compressed textures wrongly: "
    "decompress them to RGBA8 on the processor. off, dxt3, dxt5 or all. Takes several times the texture memory. Read at start.",
    rex::Allowed("off", "dxt3", "dxt5", "all"), rex::kRequiresRestart, rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_alpha_floor_coarse, false, "For comparing: an alpha test of 'greater than zero' compares with "
    "2^-13 instead of the smallest float. Read at start.", rex::kRequiresRestart, rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_discard_new_targets, false, "For comparing, Direct3D 12 only: discard each new render and depth "
    "target before its first use. Waits for the GPU at each one. Read at start.", rex::kRequiresRestart, rex::kDebugOnly);

  REX_SETTING(std::string, mcla_gpu_d3d12_own_textures, "auto", "Direct3D 12 only: give each texture that is only sampled memory of its own, which comes zeroed. auto (on for Intel Arc), on or off. Read at start.",
    rex::Allowed("auto", "on", "off"), rex::kRequiresRestart, rex::kDebugOnly);

  REX_SETTING(std::string, mcla_gpu_cutout_test, "game", "For comparing: what every alpha tested or alpha to coverage draw keeps, shadow maps included. game (the game's own rule), never (nothing is drawn) or half (pixels of at least half alpha, on every sample). Live.",
    rex::Allowed("game", "never", "half"), rex::kDebugOnly);

  REX_SETTING(std::string, mcla_gpu_cutout_leave_out, "none", "For comparing: leave out the cut-outs (alpha tested or alpha to coverage draws) of one pass. prepass: the main view's depth-only pre-pass, which the game draws at night; the colour pass then writes the depth. colour: the colour pass. shadows: the shadow maps and other depth-only views. Live.",
    rex::Allowed("none", "prepass", "colour", "shadows"), rex::kDebugOnly);

  REX_SETTING(std::string, mcla_gpu_cutout_late_depth, "auto", "Cut-outs (leaves, fences): the colour pass writes its own depth, not the pre-pass's: at night the pre-pass writes none, by day its depth is cleared once the shadows are collected. For a card that shows white or black specks around them. auto (on for Intel Arc on Direct3D 12), on or off. Live.",
    rex::Allowed("auto", "on", "off"), rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_cutout_magenta, false, "For comparing: clear the main picture to bright magenta, so that pixels nothing is drawn on show. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_d3d12_no_mips, false, "For comparing, Direct3D 12 only: read textures at their largest level only. The distance shimmers. Read at start.", rex::kRequiresRestart, rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_d3d12_static_depth_bias, false, "For comparing, Direct3D 12 only: build the depth bias into each pipeline. Read at start.", rex::kRequiresRestart, rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_d3d12_compare_all, false, "For comparing, Direct3D 12 only: turn on the mcla_gpu_d3d12_ switches and mcla_gpu_discard_new_targets. Read at start.", rex::kRequiresRestart, rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_texture_decode_job_wake, true, "Wake only the waiter for each finished texture decode job. Off uses the shared completion wake.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_texture_decode_verify, false, "Test only: every texture level the game uploads is decoded a second time with the plain "
    "per-block decoder and compared byte for byte with the fast one's; a difference is logged "
    "once per texture. Slow: it brings the old cost back.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_texture_dump, false, "Write every texture the NATIVE renderer uploads to <mods>/textures_dump/<dictionary>/"
    "<name>__<hash>.dds, once per texture per session (F2 does it for one frame). Texture mods "
    "replace a texture by the hash at the end of the file name, from "
    "<mods>/<Mod>/textures_replace/; <mods> is modloader/, mods/ or models/.", rex::kDebugOnly);

  REX_SETTING(u32, mcla_gpu_trace_count, 1, "How many consecutive frames mcla_gpu_trace_frame writes, one file each.", rex::kDebugOnly);

  REX_SETTING(u64, mcla_gpu_trace_frame, 0, "Write a raw trace of the guest frame that begins after this many guest frames (0 = off) "
                      "to mcla_gpu_trace_<frame>.txt next to the executable. A 6000-draw frame is tens of MB.", rex::kDebugOnly);

  REX_SETTING(std::string, mcla_gpu_traffic_shadows, "auto", "With SUN SHADOWS RT in use, traffic and opponents block sky and sunlight on the road (without it their original shadows are kept). Near draws detailed sun shadows for the nearest few cars. "
    "All draws detailed sun shadows for more cars over a longer distance. Off restores the original body shadows. Live.", rex::Allowed("auto", "off", "near", "all"));

  REX_SETTING(i32, mcla_gpu_traffic_shadows_cars, 0, "Diagnostic: the most cars that cast into the sun shadow map at once (the nearest ones). 0 is "
    "the setting's own (near 4, all 16); at most 24. Live.", rex::kDebugOnly, rex::Range{0, 24});

  REX_SETTING(i32, mcla_gpu_traffic_shadows_cascades, 0, "Diagnostic: the cars are drawn into the first this many of the four sun shadow cascades "
    "(each one costs the cars' draws again). 0 or 4 is all four. Live.", rex::kDebugOnly, rex::Range{0, 4});

  REX_SETTING(i32, mcla_gpu_traffic_shadows_log, 0, "Diagnostic: every this many frames print, for each traffic car drawn into the sun shadow map, a "
    "`[traffic-shadows] yaw:` line (the body's heading, the heading of the transform the shadow draw used, their "
    "difference and the car's turn rate), a `[traffic-shadows] decal:` line for each soft decal, and "
    "`[traffic-shadows] cascade frame` and `contact frame` lines for the cutoff handoff. "
    "0 is off. Live.", rex::kDebugOnly, rex::Range{0, 3600});

  REX_SETTING(f64, mcla_gpu_traffic_shadows_radius, 0.0, "Diagnostic: how far from the camera a car may be and still cast into the sun shadow map, in "
    "metres. 0 is the setting's own (near 40, all 150). Live.", rex::kDebugOnly, rex::Range{0.0, 1000.0});

  REX_SETTING(bool, mcla_gpu_traffic_shadows_rotation, true, "Diagnostic (the fix's own switch): the sun shadow of a traffic car is turned with its car. The game's shadow "
    "shader draws a car without its bone matrices, so the shadow of a car it was never meant to draw kept the "
    "model's own heading and only followed the car's position. off: the game's transform, as before the fix. Live.", rex::kDebugOnly);

  REX_SETTING(std::string, mcla_gpu_metalfx_mode, "native_aa", "MetalFX quality mode: auto, native_aa, quality, balanced, performance or ultra_performance. auto, the Mac's default, picks the least aggressive mode that holds 60 fps on this Mac at this screen size, or else one that holds a steady 30, and caps the frame rate to match, never above your own cap. Live.");

  REX_SETTING(std::string, mcla_gpu_upscaler, "off", "Upscaling of the 3D scene: off, fsr31 (AMD FSR 3.1), fsr4 (AMD FSR 4, only where the "
    "graphics card and driver run it) or dlss (NVIDIA DLSS, only on an NVIDIA RTX card, with "
    "NVIDIA's files next to the game). The scene is moved by a different sub-pixel amount every "
    "frame and the upscaler rebuilds a sharper, steadier picture from the frames; the menus, the "
    "HUD and the bloom, glow and tone map stay at full size. The picture it makes is the size of "
    "the window (its 16:9 area), whatever mcla_gpu_resolution_scale says, and the scene is drawn "
    "at the mode's share of that. While one is on, FXAA and SMAA are "
    "held off and MSAA is 1 sample (your MSAA choice, mcla_gpu_msaa, is kept and comes back when "
    "the upscaler is off). A choice this PC cannot run is treated as off. Live: turning an "
    "upscaler on, off or to another one is made at a frame boundary once the new one is ready, "
    "while the old one keeps working (FSR in about half a "
    "second, DLSS in several seconds). The exception is DLSS on Vulkan: that graphics device is "
    "made through NVIDIA's Streamline only when dlss is the saved choice at the start (it adds "
    "several seconds to every start), so choosing dlss in a Vulkan game started with something "
    "else is saved and applies at the next start, and the menu offers a restart. Until then the "
    "game keeps what it runs (the upscaler and its mode as they were, or none), it is not turned "
    "off.");

  REX_SETTING(std::string, mcla_gpu_xess_mode, "native_aa", "Intel XeSS quality mode. Saves native_aa, "
    "ultra_quality_plus, ultra_quality, quality, balanced, performance or ultra_performance. "
    "Applies only while XeSS runs.");

  REX_SETTING(bool, mcla_gpu_upscaler_lazy_load, true, "Debug (A/B): load the upscalers' libraries only when they are needed. On (the default): "
    "AMD's FidelityFX runtime (amd_fidelityfx_upscaler_*.dll, 35 to 55 MiB) is opened when an FSR "
    "is first used, not at every start (an AMD graphics card still asks it at the start, because "
    "only the runtime can say whether FSR 4 is offered), and NVIDIA's Streamline and DLSS (D3D12 on "
    "an RTX card) start their background warm-up only once the player is at the UPSCALING or FRAME "
    "GENERATION row or DLSS frame generation is chosen, not five seconds after every start; DLSS and FSR "
    "chosen at the start load at the start as always. Off: the old behaviour, FidelityFX opened by "
    "every start and the DLSS warm-up five seconds after the game first draws. Read at the start.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(i32, mcla_gpu_upscaler_mask_test, 0, "Diagnostic: tests whether the upscalers read their mask inputs. 1 gives the reactive mask (what "
    "FSR calls reactive; DLSS's bias-current-colour and reactive hints) every pixel at 1, 2 gives the "
    "transparency and composition mask every pixel at 1, 3 both. An upscaler that reads a mask then "
    "stops trusting its history: the picture loses its smoothness over time (edges crawl, thin lines "
    "flicker); one that does not read it looks as before. Only while FSR or DLSS runs. 0: the real "
    "masks. Live.", rex::Range{0, 3}, rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_upscaler_inputs_lean, true, "Combine the upscaler's depth and motion passes and resolve both masks together when present. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_upscaler_inputs_verify, false, "Record separate and combined upscaler input passes in the same frame for GPU capture. The combined passes write last. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_upscaler_masks, true, "Whether the upscalers get the reactive mask (the cars' shadow decals, particles, light "
    "volumes) and the transparency and composition mask (car glass): on, they are drawn "
    "(upscaler_masks.h). Off: no mask is made and the upscaler trusts its history everywhere, "
    "for A/B (a mask that is wrong shows as shimmer where it covers). Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_upscaler_post_reads_output, true, "While FSR or DLSS draws the scene at the output's size (FSR's Native "
    "AA, DLAA): the game's post chain before the upscale (the half-size downsample that the bloom's bright pass, "
    "the exposure and the motion blur's half-size layer are made from) reads the previous frame's upscaled "
    "picture, as it does at every other mode. Off: the old path, the raw jittered scene at that size, kept for "
    "A/B. Live.", rex::kDebugOnly);

  REX_SETTING(f64, mcla_gpu_upscaler_sharpness, 0.2, "How much the FSR upscalers sharpen their picture (AMD's RCAS pass), 0 to 1: 0 adds no "
    "sharpening, 1 the most. DLSS has no sharpening. Live.", rex::Range{0.0, 1.0});

  // Test levers for the static-scene flicker analysis (debug only, live, never saved; defaults = the
  // behaviour without them).
  REX_SETTING(bool, mcla_gpu_upscaler_zero_jitter, false, "While FSR or DLSS draws the scene: no sub-pixel jitter at all. The projection is not moved and "
    "the upscaler is told a jitter of 0 (one value, so the draws, the motion vectors and the upscaler "
    "agree). The upscaler then has no sub-pixel samples to rebuild detail from and the picture is "
    "no sharper than the render size; a flicker that follows the jitter phase is gone with it, one "
    "that stays is not the jitter's. For A/B. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_validate, false, "Run the record validator on every record besides the replay: per-record counters and "
    "the mcla_gpu_validation_*.csv files next to the executable. Decodes every draw a second time on the render "
    "thread (3.5-7 ms/frame in testing).", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mcla_gpu_verify_constants, false, "Compare every 64-byte block of both constant banks on every draw, not only the "
    "blocks the guest's dirty masks name, and send (and count) any that changed without its dirty bit. Costs guest "
    "CPU per draw. Off by default since testing found no block outside the masks; the guest's XXH3 of both banks "
    "every 32 draws still checks the rebuilt banks.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(u32, mcla_gpu_vram_budget_mb, 0, "Test (debug): pretend the video memory budget is this many MiB when the adapter's own is larger "
    "(0: the adapter's). Everything that asks the budget sees the smaller number against the real use: "
    "the caches' trimming (vram_budget.h), the room checks of frame generation and of the FidelityFX "
    "upscaler's contexts (vram_room.h). The way to see the NO ROOM paths and the trimming on a card "
    "that has plenty (a 4 GB card is 3900). Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_vram_savings, true, "Share non-overlapping render targets, store reflection colour in a smaller format, and release histories for disabled effects. Live.", rex::kDebugOnly);

  REX_SETTING(u32, mcla_gpu_vram_log, 600, "Diagnostic: every this many frames (at the next check of the video memory, every 30 frames), "
    "log how much video memory the process uses against the budget the system gives it, and what "
    "the texture, resolve product, EDRAM target and resolve memory caches hold, whether or not "
    "memory is short. For a report of stutter or crashes on a card with little video memory. "
    "0: off.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_vsync, false, "Present on vertical blank. Read every frame.");

  REX_SETTING(std::string, mcla_gpu_watch_base, "", "Diagnostic: a guest physical address in hex. Every resolve into, product "
    "activated or deactivated over, texture fetched from and resolve-memory decode of "
    "[base, base + mcla_gpu_watch_size) is logged in order with the guest frame and draw: the "
    "last 1500 events are kept until the first decode of the range, then written out with "
    "every later one (at most 20000 lines). Empty: off.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(u32, mcla_gpu_watch_capture, 1, "Diagnostic, with mcla_gpu_watch_base: a RenderDoc capture of the frame after 1 = the first "
    "decode of the range from the resolve memory, 2 = the first product over it deactivated by "
    "another resolve. 0: none. Needs the game started under RenderDoc.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(std::string, mcla_gpu_watch_size, "400000", "Diagnostic: the length, in hex, of mcla_gpu_watch_base's range.", rex::kDebugOnly, rex::kRequiresRestart);

  // The switch over the renderer work of 17/10/2026, asked for by
  // the user, live: on, every part of it runs as its own cvar says; off, the
  // renderer does what it did before that day.
  REX_SETTING(bool, mcla_gpu_work_17oct, true, "On/off for all of the renderer work of 17/10/2026: the half-pixel fill of "
    "scaled resolves (mcla_gpu_resolve_fill_half_pixel), the depth bias times the scale "
    "(mcla_gpu_scale_depth_bias), the delayed colour encodes "
    "(mcla_gpu_resolve_memory_encode_delay) and the encode batch counters. Off: as before "
    "that day. Hot reload.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_impostor_native_size, true, "Draw 128x128 foliage impostors at the game's original size. "
    "Off lets Sharp Minimap scale these textures as before. Applies live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_ui_minimap_scale, true, "Draw the minimap, the D-pad quick map, the phone screen and menu pages at the render scale from 1.25x. "
    "This sharpens map roads and icons and menu text at 1080p and 4K. Turning it off keeps the game's original sizes. "
    "Higher render scales use more video memory. Applies live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_ui_sharp, true, "Sharper HUD and menu art where the game's bitmaps are blown up (a render scale above 1.25x of the console's 720p "
    "picture: 1080p and 4K windows). The game's buttons, icons, panels and text are bitmaps made for the console's "
    "1280x720 picture, drawn with a bilinear filter, so at 4K every texel is three pixels of soft edge. This reads them "
    "with a sharper filter (Catmull-Rom on the colour) and steepens the alpha across a bitmap's edges so that glyphs and "
    "icon outlines stay about one pixel soft, like a distance-field font. Off is the game's own picture, bit for bit; at "
    "720p (render scale 1x) it is the game's either way. Needs the shader pack's variant file (ui_sharp). Live; the "
    "first time it shows, the graphics card builds its shaders (a short stutter).", rex::kDebugOnly);

  REX_SETTING(bool, mcla_ui_sharp_census, false, "Debug: every 600 frames, log the textures the HUD and menus read (the draws after the scene is composed, the "
    "menus' render-to-texture views, and the frames that have no scene: loading, title, movies): the pixel shader, the "
    "texture's format, size, name and dictionary, the sampler's filters, the render scale of the target and how many "
    "reads were magnified. What the UI sharpening (mcla_ui_sharp) is tuned from. Live.", rex::kDebugOnly);

  REX_SETTING(f64, mcla_ui_sharp_strength, 1.0, "Debug: how hard mcla_ui_sharp works. 1 is full Catmull-Rom on the colour and an alpha edge about one pixel wide; "
    "0.5 is half of it; 2 doubles the edge gain (a harder edge, more aliasing). Live.", rex::kDebugOnly, rex::Range{0.0, 2.0});

  REX_SETTING(bool, precache_pipelines, false, "Prepares the graphics pipelines the game compiles while it starts, and closes, without "
    "starting the game: no window, no graphics output. The launcher runs this at the end of its "
    "setup (after the shader packs are built), so that the first start has no shaders to compile "
    "and no pipeline pending. It fills the graphics driver's own cache for this PC; it does not "
    "have to be repeated until the driver, the game files or LARecomp change (the next run "
    "notices and does nothing when everything is current). Progress is printed to the console. "
    "Exit code 0 when the pipelines are prepared or need nothing.", rex::kRequiresRestart, rex::kDebugOnly);

  REX_SETTING(std::string, precache_pipelines_backend, "", "With precache_pipelines: which graphics API to prepare. Empty (or auto) is the one the game "
    "runs on (graphics_backend). d3d12 or vulkan prepares that one; one API per run.", rex::kRequiresRestart, rex::kDebugOnly);

  REX_SETTING(bool, precache_pipelines_force, false, "With precache_pipelines: prepare even when the last run says the pipelines are current. For "
    "after the graphics driver's shader cache was cleared (Windows' Disk Cleanup does that).", rex::kRequiresRestart, rex::kDebugOnly);

  REX_SETTING(i32, precache_pipelines_threads, 0, "With precache_pipelines: how many threads compile the pipelines. 0 uses every processor but "
    "one. A lower number leaves the PC more usable meanwhile, and the preparation takes longer.", rex::Range{0, 16}, rex::kRequiresRestart, rex::kDebugOnly);

  REX_SETTING(std::string, shader_pack_dir, "", "The folder the shader packs (mcla_shaders.v9.pack and mcla_shaders_variants.v4.pack) are read from "
    "and built into. Empty: the cache/shaders folder next to the program or, where that folder "
    "cannot be written to, larecomp/cache/shaders in the local application data folder; a pack "
    "left in the program's assets folder by an older install is still used when there is none "
    "in that folder. When this is set, only this folder is used.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(i32, shader_pack_threads, 0, "How many threads build the shader packs from your game files on the first start. 0 chooses "
    "by itself from the processor's cores and the free memory. A lower number leaves the PC more "
    "usable during the build, which then takes longer.", rex::Range{0, 64}, rex::kRequiresRestart, rex::kDebugOnly);

};

inline larecomp::StaticImmortal<GPUSettings> g_gpu_storage;
inline constexpr GPUSettings& g_gpu = g_gpu_storage.value;

constinit inline auto& build_shader_packs = g_gpu.build_shader_packs;
constinit inline auto& build_shader_packs_force = g_gpu.build_shader_packs_force;
constinit inline auto& build_city_pack = g_gpu.build_city_pack;
constinit inline auto& build_city_pack_force = g_gpu.build_city_pack_force;
constinit inline auto& build_city_hit = g_gpu.build_city_hit;
constinit inline auto& build_city_hit_force = g_gpu.build_city_hit_force;
constinit inline auto& check_city_hit = g_gpu.check_city_hit;
constinit inline auto& check_city_hit_deep = g_gpu.check_city_hit_deep;
constinit inline auto& mcla_compare_effect = g_gpu.mcla_compare_effect;
constinit inline auto& mcla_compare_label_seconds = g_gpu.mcla_compare_label_seconds;
constinit inline auto& mcla_gpu_a2c_dither_all = g_gpu.mcla_gpu_a2c_dither_all;
constinit inline auto& mcla_gpu_aa = g_gpu.mcla_gpu_aa;
constinit inline auto& mcla_gpu_ab_interleave = g_gpu.mcla_gpu_ab_interleave;
constinit inline auto& mcla_gpu_adapter = g_gpu.mcla_gpu_adapter;
constinit inline auto& mcla_gpu_anisotropy = g_gpu.mcla_gpu_anisotropy;
constinit inline auto& mcla_gpu_ao = g_gpu.mcla_gpu_ao;
constinit inline auto& mcla_gpu_ao_cheap = g_gpu.mcla_gpu_ao_cheap;
constinit inline auto& mcla_gpu_ao_rotating_grid = g_gpu.mcla_gpu_ao_rotating_grid;
constinit inline auto& mcla_gpu_ao_bitmask = g_gpu.mcla_gpu_ao_bitmask;
constinit inline auto& mcla_gpu_ao_blue_noise = g_gpu.mcla_gpu_ao_blue_noise;
constinit inline auto& mcla_gpu_ao_car_reach = g_gpu.mcla_gpu_ao_car_reach;
constinit inline auto& mcla_gpu_ao_census = g_gpu.mcla_gpu_ao_census;
constinit inline auto& mcla_gpu_ao_fade_end = g_gpu.mcla_gpu_ao_fade_end;
constinit inline auto& mcla_gpu_ao_fast_math = g_gpu.mcla_gpu_ao_fast_math;
constinit inline auto& mcla_gpu_ao_gbuffer_agree = g_gpu.mcla_gpu_ao_gbuffer_agree;
constinit inline auto& mcla_gpu_ao_gbuffer_normals = g_gpu.mcla_gpu_ao_gbuffer_normals;
constinit inline auto& mcla_gpu_ao_half_above_1080 = g_gpu.mcla_gpu_ao_half_above_1080;
constinit inline auto& mcla_gpu_ao_uncovered_road = g_gpu.mcla_gpu_ao_uncovered_road;
constinit inline auto& mcla_gpu_ao_history = g_gpu.mcla_gpu_ao_history;
constinit inline auto& mcla_gpu_ao_intensity = g_gpu.mcla_gpu_ao_intensity;
constinit inline auto& mcla_gpu_ao_paint = g_gpu.mcla_gpu_ao_paint;
constinit inline auto& mcla_gpu_ao_rt = g_gpu.mcla_gpu_ao_rt;
constinit inline auto& mcla_gpu_ao_rt_length = g_gpu.mcla_gpu_ao_rt_length;
constinit inline auto& mcla_gpu_ao_rt_rays = g_gpu.mcla_gpu_ao_rt_rays;
constinit inline auto& mcla_gpu_ao_stable = g_gpu.mcla_gpu_ao_stable;
constinit inline auto& mcla_gpu_ao_view = g_gpu.mcla_gpu_ao_view;
constinit inline auto& mcla_gpu_batch_draws = g_gpu.mcla_gpu_batch_draws;
constinit inline auto& mcla_gpu_bloom_scale = g_gpu.mcla_gpu_bloom_scale;
constinit inline auto& mcla_gpu_car_chrome_occlusion = g_gpu.mcla_gpu_car_chrome_occlusion;
constinit inline auto& mcla_gpu_car_chrome_rt_others = g_gpu.mcla_gpu_car_chrome_rt_others;
constinit inline auto& mcla_gpu_car_dump = g_gpu.mcla_gpu_car_dump;
constinit inline auto& mcla_gpu_car_dump_id = g_gpu.mcla_gpu_car_dump_id;
constinit inline auto& mcla_gpu_car_frame_log = g_gpu.mcla_gpu_car_frame_log;
constinit inline auto& mcla_gpu_car_model_walk = g_gpu.mcla_gpu_car_model_walk;
constinit inline auto& mcla_gpu_car_rt_cars = g_gpu.mcla_gpu_car_rt_cars;
constinit inline auto& mcla_gpu_car_rt_cars_match = g_gpu.mcla_gpu_car_rt_cars_match;
constinit inline auto& mcla_gpu_car_rt_cars_memory = g_gpu.mcla_gpu_car_rt_cars_memory;
constinit inline auto& mcla_gpu_car_rt_cars_model = g_gpu.mcla_gpu_car_rt_cars_model;
constinit inline auto& mcla_gpu_car_rt_cars_parked = g_gpu.mcla_gpu_car_rt_cars_parked;
constinit inline auto& mcla_gpu_car_rt_parked_paint = g_gpu.mcla_gpu_car_rt_parked_paint;
constinit inline auto& mcla_gpu_rt_scene_independent_cars = g_gpu.mcla_gpu_rt_scene_independent_cars;
constinit inline auto& mcla_gpu_car_rt_cars_radius = g_gpu.mcla_gpu_car_rt_cars_radius;
constinit inline auto& mcla_gpu_car_rt_cars_traffic = g_gpu.mcla_gpu_car_rt_cars_traffic;
constinit inline auto& mcla_gpu_car_rt_cars_wheels = g_gpu.mcla_gpu_car_rt_cars_wheels;
constinit inline auto& mcla_gpu_car_rt_check = g_gpu.mcla_gpu_car_rt_check;
constinit inline auto& mcla_gpu_car_rt_hit_shading = g_gpu.mcla_gpu_car_rt_hit_shading;
constinit inline auto& mcla_gpu_car_rt_hit_shadow = g_gpu.mcla_gpu_car_rt_hit_shadow;
constinit inline auto& mcla_gpu_car_rt_hit_gain = g_gpu.mcla_gpu_car_rt_hit_gain;
constinit inline auto& mcla_gpu_car_rt_hit_ambient = g_gpu.mcla_gpu_car_rt_hit_ambient;
constinit inline auto& mcla_gpu_car_rt_hit_spec = g_gpu.mcla_gpu_car_rt_hit_spec;
constinit inline auto& mcla_gpu_car_rt_hit_detail = g_gpu.mcla_gpu_car_rt_hit_detail;
constinit inline auto& mcla_gpu_car_rt_hit_reach = g_gpu.mcla_gpu_car_rt_hit_reach;
constinit inline auto& mcla_gpu_car_rt_clearcoat = g_gpu.mcla_gpu_car_rt_clearcoat;
constinit inline auto& mcla_gpu_car_rt_coat_layer = g_gpu.mcla_gpu_car_rt_coat_layer;
constinit inline auto& mcla_gpu_car_rt_hit_calibrate = g_gpu.mcla_gpu_car_rt_hit_calibrate;
constinit inline auto& mcla_gpu_car_rt_hit_cascade = g_gpu.mcla_gpu_car_rt_hit_cascade;
constinit inline auto& mcla_gpu_car_rt_lamps = g_gpu.mcla_gpu_car_rt_lamps;
constinit inline auto& mcla_gpu_car_rt_traffic_refl = g_gpu.mcla_gpu_car_rt_traffic_refl;
constinit inline auto& mcla_gpu_car_rt_masks = g_gpu.mcla_gpu_car_rt_masks;
constinit inline auto& mcla_gpu_rt_shadows = g_gpu.mcla_gpu_rt_shadows;
constinit inline auto& mcla_gpu_city_rt_sun = g_gpu.mcla_gpu_city_rt_sun;
constinit inline auto& mcla_gpu_city_rt_rays = g_gpu.mcla_gpu_city_rt_rays;
constinit inline auto& mcla_gpu_city_rt_alpha = g_gpu.mcla_gpu_city_rt_alpha;
constinit inline auto& mcla_gpu_city_rt_alpha_ref = g_gpu.mcla_gpu_city_rt_alpha_ref;
constinit inline auto& mcla_gpu_city_rt_alpha_view = g_gpu.mcla_gpu_city_rt_alpha_view;
constinit inline auto& mcla_gpu_city_rt_build_budget = g_gpu.mcla_gpu_city_rt_build_budget;
constinit inline auto& mcla_gpu_city_rt_distance_view = g_gpu.mcla_gpu_city_rt_distance_view;
constinit inline auto& mcla_gpu_city_rt_fixed_selection = g_gpu.mcla_gpu_city_rt_fixed_selection;
constinit inline auto& mcla_gpu_city_rt_car_coverage = g_gpu.mcla_gpu_city_rt_car_coverage;
constinit inline auto& mcla_gpu_city_rt_window_rule = g_gpu.mcla_gpu_city_rt_window_rule;
constinit inline auto& mcla_gpu_city_rt_compaction = g_gpu.mcla_gpu_city_rt_compaction;
constinit inline auto& mcla_gpu_rt_tlas_reuse = g_gpu.mcla_gpu_rt_tlas_reuse;
constinit inline auto& mcla_gpu_rt_tlas_fast_build = g_gpu.mcla_gpu_rt_tlas_fast_build;
constinit inline auto& mcla_gpu_city_rt_radius = g_gpu.mcla_gpu_city_rt_radius;
constinit inline auto& mcla_gpu_city_rt_range = g_gpu.mcla_gpu_city_rt_range;
constinit inline auto& mcla_gpu_city_rt_films = g_gpu.mcla_gpu_city_rt_films;
constinit inline auto& mcla_gpu_city_rt_check = g_gpu.mcla_gpu_city_rt_check;
constinit inline auto& mcla_gpu_city_rt_view = g_gpu.mcla_gpu_city_rt_view;
constinit inline auto& mcla_gpu_city_hit_data = g_gpu.mcla_gpu_city_hit_data;
constinit inline auto& mcla_gpu_city_hit_textures = g_gpu.mcla_gpu_city_hit_textures;
constinit inline auto& mcla_gpu_city_hit_probe = g_gpu.mcla_gpu_city_hit_probe;
constinit inline auto& mcla_gpu_rt_reflections = g_gpu.mcla_gpu_rt_reflections;
constinit inline auto& mcla_gpu_city_refl_screen = g_gpu.mcla_gpu_city_refl_screen;
constinit inline auto& mcla_gpu_city_refl_coat = g_gpu.mcla_gpu_city_refl_coat;
constinit inline auto& mcla_gpu_city_refl_reach = g_gpu.mcla_gpu_city_refl_reach;
constinit inline auto& mcla_gpu_city_refl_view = g_gpu.mcla_gpu_city_refl_view;
constinit inline auto& mcla_gpu_city_refl_chrome = g_gpu.mcla_gpu_city_refl_chrome;
constinit inline auto& mcla_gpu_city_refl_glass = g_gpu.mcla_gpu_city_refl_glass;
constinit inline auto& mcla_gpu_city_refl_lamps = g_gpu.mcla_gpu_city_refl_lamps;
constinit inline auto& mcla_gpu_city_refl_world_light = g_gpu.mcla_gpu_city_refl_world_light;
constinit inline auto& mcla_gpu_car_rt_opp_refl = g_gpu.mcla_gpu_car_rt_opp_refl;
constinit inline auto& mcla_gpu_car_rt_opp_refl_rays = g_gpu.mcla_gpu_car_rt_opp_refl_rays;
constinit inline auto& mcla_gpu_car_rt_opp_refl_texels = g_gpu.mcla_gpu_car_rt_opp_refl_texels;
constinit inline auto& mcla_gpu_car_rt_paint_gamma = g_gpu.mcla_gpu_car_rt_paint_gamma;
constinit inline auto& mcla_gpu_car_rt_paint_lit = g_gpu.mcla_gpu_car_rt_paint_lit;
constinit inline auto& mcla_gpu_car_rt_view = g_gpu.mcla_gpu_car_rt_view;
constinit inline auto& mcla_gpu_car_selfrefl = g_gpu.mcla_gpu_car_selfrefl;
constinit inline auto& mcla_gpu_car_selfrefl_full = g_gpu.mcla_gpu_car_selfrefl_full;
constinit inline auto& mcla_gpu_car_selfrefl_gain = g_gpu.mcla_gpu_car_selfrefl_gain;
constinit inline auto& mcla_gpu_car_selfrefl_history = g_gpu.mcla_gpu_car_selfrefl_history;
constinit inline auto& mcla_gpu_car_selfrefl_length = g_gpu.mcla_gpu_car_selfrefl_length;
constinit inline auto& mcla_gpu_car_selfrefl_rt = g_gpu.mcla_gpu_car_selfrefl_rt;
constinit inline auto& mcla_gpu_car_selfrefl_rt_denoise = g_gpu.mcla_gpu_car_selfrefl_rt_denoise;
constinit inline auto& mcla_gpu_car_history_tiles = g_gpu.mcla_gpu_car_history_tiles;
constinit inline auto& mcla_gpu_car_rt_paint_one_ray = g_gpu.mcla_gpu_car_rt_paint_one_ray;
constinit inline auto& mcla_gpu_car_selfrefl_rt_resolve = g_gpu.mcla_gpu_car_selfrefl_rt_resolve;
constinit inline auto& mcla_gpu_car_selfrefl_rt_gloss = g_gpu.mcla_gpu_car_selfrefl_rt_gloss;
constinit inline auto& mcla_gpu_car_selfrefl_rt_length = g_gpu.mcla_gpu_car_selfrefl_rt_length;
constinit inline auto& mcla_gpu_car_selfrefl_rt_parts = g_gpu.mcla_gpu_car_selfrefl_rt_parts;
constinit inline auto& mcla_gpu_car_selfrefl_source = g_gpu.mcla_gpu_car_selfrefl_source;
constinit inline auto& mcla_gpu_car_selfrefl_steps = g_gpu.mcla_gpu_car_selfrefl_steps;
constinit inline auto& mcla_gpu_car_selfrefl_strength = g_gpu.mcla_gpu_car_selfrefl_strength;
constinit inline auto& mcla_gpu_car_selfrefl_test = g_gpu.mcla_gpu_car_selfrefl_test;
constinit inline auto& mcla_gpu_car_selfrefl_thickness = g_gpu.mcla_gpu_car_selfrefl_thickness;
constinit inline auto& mcla_gpu_car_selfrefl_view = g_gpu.mcla_gpu_car_selfrefl_view;
constinit inline auto& mcla_gpu_car_shadow_map = g_gpu.mcla_gpu_car_shadow_map;
constinit inline auto& mcla_gpu_car_shadow_map_owns = g_gpu.mcla_gpu_car_shadow_map_owns;
constinit inline auto& mcla_gpu_car_shadow_map_view = g_gpu.mcla_gpu_car_shadow_map_view;
constinit inline auto& mcla_gpu_light_shadows = g_gpu.mcla_gpu_light_shadows;
constinit inline auto& mcla_gpu_headlight_shadow_test = g_gpu.mcla_gpu_headlight_shadow_test;
constinit inline auto& mcla_gpu_headlight_shadow_view = g_gpu.mcla_gpu_headlight_shadow_view;
constinit inline auto& mcla_gpu_headlight_shadow_skip = g_gpu.mcla_gpu_headlight_shadow_skip;
constinit inline auto& mcla_gpu_headlight_shadow_cull = g_gpu.mcla_gpu_headlight_shadow_cull;
constinit inline auto& mcla_gpu_headlight_shadow_views = g_gpu.mcla_gpu_headlight_shadow_views;
constinit inline auto& mcla_gpu_headlight_shadow_bias = g_gpu.mcla_gpu_headlight_shadow_bias;
constinit inline auto& mcla_gpu_headlight_shadow_cone = g_gpu.mcla_gpu_headlight_shadow_cone;
constinit inline auto& mcla_gpu_headlight_shadow_skirt = g_gpu.mcla_gpu_headlight_shadow_skirt;
constinit inline auto& mcla_gpu_headlight_shadow_lamp_cm = g_gpu.mcla_gpu_headlight_shadow_lamp_cm;
constinit inline auto& mcla_gpu_headlight_shadow_kernel = g_gpu.mcla_gpu_headlight_shadow_kernel;
constinit inline auto& mcla_gpu_census_ps = g_gpu.mcla_gpu_census_ps;
constinit inline auto& mcla_gpu_census_scale = g_gpu.mcla_gpu_census_scale;
constinit inline auto& mcla_gpu_census_targets = g_gpu.mcla_gpu_census_targets;
constinit inline auto& mcla_gpu_class = g_gpu.mcla_gpu_class;
constinit inline auto& mcla_gpu_rt_tier = g_gpu.mcla_gpu_rt_tier;
constinit inline auto& mcla_gpu_rt_bench = g_gpu.mcla_gpu_rt_bench;
constinit inline auto& mcla_gpu_contact_shadows = g_gpu.mcla_gpu_contact_shadows;
constinit inline auto& mcla_gpu_contact_blockers = g_gpu.mcla_gpu_contact_blockers;
constinit inline auto& mcla_gpu_contact_bend_thickness = g_gpu.mcla_gpu_contact_bend_thickness;
constinit inline auto& mcla_gpu_contact_bend_threshold = g_gpu.mcla_gpu_contact_bend_threshold;
constinit inline auto& mcla_gpu_contact_bend_contrast = g_gpu.mcla_gpu_contact_bend_contrast;
constinit inline auto& mcla_gpu_contact_bend_ignore_edges = g_gpu.mcla_gpu_contact_bend_ignore_edges;
constinit inline auto& mcla_gpu_contact_bend_offset = g_gpu.mcla_gpu_contact_bend_offset;
constinit inline auto& mcla_gpu_contact_bend_precision = g_gpu.mcla_gpu_contact_bend_precision;
constinit inline auto& mcla_gpu_contact_bend_view = g_gpu.mcla_gpu_contact_bend_view;
constinit inline auto& mcla_gpu_cabin_sun_shadow = g_gpu.mcla_gpu_cabin_sun_shadow;
constinit inline auto& mcla_gpu_contact_shadows_car_map_march = g_gpu.mcla_gpu_contact_shadows_car_map_march;
constinit inline auto& mcla_gpu_contact_shadows_car_sun = g_gpu.mcla_gpu_contact_shadows_car_sun;
constinit inline auto& mcla_gpu_contact_shadows_fade = g_gpu.mcla_gpu_contact_shadows_fade;
constinit inline auto& mcla_gpu_contact_shadows_fast = g_gpu.mcla_gpu_contact_shadows_fast;
constinit inline auto& mcla_gpu_contact_shadows_length = g_gpu.mcla_gpu_contact_shadows_length;
constinit inline auto& mcla_gpu_contact_shadows_mask_gain = g_gpu.mcla_gpu_contact_shadows_mask_gain;
constinit inline auto& mcla_gpu_contact_shadows_thickness = g_gpu.mcla_gpu_contact_shadows_thickness;
constinit inline auto& mcla_gpu_contact_shadows_view = g_gpu.mcla_gpu_contact_shadows_view;
constinit inline auto& mcla_gpu_contact_skip_stat = g_gpu.mcla_gpu_contact_skip_stat;
constinit inline auto& mcla_gpu_coverage_queries = g_gpu.mcla_gpu_coverage_queries;
constinit inline auto& mcla_gpu_debug_layer = g_gpu.mcla_gpu_debug_layer;
constinit inline auto& mcla_gpu_d3d12_chain_hook = g_gpu.mcla_gpu_d3d12_chain_hook;
constinit inline auto& mcla_gpu_vendor_denoiser = g_gpu.mcla_gpu_vendor_denoiser;
constinit inline auto& mcla_gpu_denoiser = g_gpu.mcla_gpu_denoiser;
constinit inline auto& mcla_gpu_dlss_mask_tags = g_gpu.mcla_gpu_dlss_mask_tags;
constinit inline auto& mcla_gpu_dlss_mode = g_gpu.mcla_gpu_dlss_mode;
constinit inline auto& mcla_gpu_dlss_rr = g_gpu.mcla_gpu_dlss_rr;
constinit inline auto& mcla_gpu_ray_regen = g_gpu.mcla_gpu_ray_regen;
constinit inline auto& mcla_gpu_ray_regen_ssr = g_gpu.mcla_gpu_ray_regen_ssr;
constinit inline auto& mcla_gpu_dlss_rr_view = g_gpu.mcla_gpu_dlss_rr_view;
constinit inline auto& mcla_gpu_dlss_rr_test = g_gpu.mcla_gpu_dlss_rr_test;
constinit inline auto& mcla_gpu_dlss_rr_ssr = g_gpu.mcla_gpu_dlss_rr_ssr;
constinit inline auto& mcla_gpu_dlss_rr_car_refl = g_gpu.mcla_gpu_dlss_rr_car_refl;
constinit inline auto& mcla_gpu_dlss_rr_rt_gi = g_gpu.mcla_gpu_dlss_rr_rt_gi;
constinit inline auto& mcla_gpu_dlss_rr_rt_lights = g_gpu.mcla_gpu_dlss_rr_rt_lights;
constinit inline auto& mcla_gpu_dlss_rr_rt_ao = g_gpu.mcla_gpu_dlss_rr_rt_ao;
constinit inline auto& mcla_gpu_edram_aliasing = g_gpu.mcla_gpu_edram_aliasing;
constinit inline auto& mcla_gpu_edram_capture = g_gpu.mcla_gpu_edram_capture;
constinit inline auto& mcla_gpu_env_resolution = g_gpu.mcla_gpu_env_resolution;
constinit inline auto& mcla_gpu_env_fallback = g_gpu.mcla_gpu_env_fallback;
constinit inline auto& mcla_gpu_env_hold = g_gpu.mcla_gpu_env_hold;
constinit inline auto& mcla_gpu_hud_map_hold = g_gpu.mcla_gpu_hud_map_hold;
constinit inline auto& mcla_gpu_flicker_probe = g_gpu.mcla_gpu_flicker_probe;
constinit inline auto& mcla_gpu_flicker_probe_dumps = g_gpu.mcla_gpu_flicker_probe_dumps;
constinit inline auto& mcla_gpu_flicker_probe_shots = g_gpu.mcla_gpu_flicker_probe_shots;
constinit inline auto& mcla_gpu_frame_generation = g_gpu.mcla_gpu_frame_generation;
constinit inline auto& mcla_gpu_frame_generation_early_copy = g_gpu.mcla_gpu_frame_generation_early_copy;
constinit inline auto& mcla_gpu_frame_generation_fps_limit = g_gpu.mcla_gpu_frame_generation_fps_limit;
constinit inline auto& mcla_gpu_frame_generation_multiplier = g_gpu.mcla_gpu_frame_generation_multiplier;
constinit inline auto& mcla_gpu_frame_generation_shared_queue = g_gpu.mcla_gpu_frame_generation_shared_queue;
constinit inline auto& mcla_gpu_frame_generation_tearing = g_gpu.mcla_gpu_frame_generation_tearing;
constinit inline auto& mcla_gpu_fsr = g_gpu.mcla_gpu_fsr;
constinit inline auto& mcla_gpu_fsr31_mode = g_gpu.mcla_gpu_fsr31_mode;
constinit inline auto& mcla_gpu_fsr4_mode = g_gpu.mcla_gpu_fsr4_mode;
constinit inline auto& mcla_gpu_fsr_debug_view = g_gpu.mcla_gpu_fsr_debug_view;
constinit inline auto& mcla_gpu_fsr_max_passes = g_gpu.mcla_gpu_fsr_max_passes;
constinit inline auto& mcla_gpu_fsr_min_disocclusion_accumulation = g_gpu.mcla_gpu_fsr_min_disocclusion_accumulation;
constinit inline auto& mcla_gpu_fsr_preset = g_gpu.mcla_gpu_fsr_preset;
constinit inline auto& mcla_gpu_fsr_shading_change_scale = g_gpu.mcla_gpu_fsr_shading_change_scale;
constinit inline auto& mcla_gpu_fsr_sharpness = g_gpu.mcla_gpu_fsr_sharpness;
constinit inline auto& mcla_gpu_fsr_velocity_factor = g_gpu.mcla_gpu_fsr_velocity_factor;
constinit inline auto& mcla_gpu_gbuffer = g_gpu.mcla_gpu_gbuffer;
constinit inline auto& mcla_gpu_gbuffer_attach = g_gpu.mcla_gpu_gbuffer_attach;
constinit inline auto& mcla_gpu_gbuffer_texture_rows = g_gpu.mcla_gpu_gbuffer_texture_rows;
constinit inline auto& mcla_gpu_gbuffer_view = g_gpu.mcla_gpu_gbuffer_view;
constinit inline auto& mcla_gpu_screen_extract = g_gpu.mcla_gpu_screen_extract;
constinit inline auto& mcla_gpu_screen_hiz_fused = g_gpu.mcla_gpu_screen_hiz_fused;
constinit inline auto& mcla_gpu_screen_view = g_gpu.mcla_gpu_screen_view;
constinit inline auto& mcla_gpu_screen_view_level = g_gpu.mcla_gpu_screen_view_level;
constinit inline auto& mcla_gpu_ssr = g_gpu.mcla_gpu_ssr;
constinit inline auto& mcla_gpu_ssr_view = g_gpu.mcla_gpu_ssr_view;
constinit inline auto& mcla_gpu_rt_gi = g_gpu.mcla_gpu_rt_gi;
constinit inline auto& mcla_gpu_rt_gi_view = g_gpu.mcla_gpu_rt_gi_view;
constinit inline auto& mcla_gpu_rt_gi_daylight_recovery = g_gpu.mcla_gpu_rt_gi_daylight_recovery;
constinit inline auto& mcla_gpu_rt_gi_bounces = g_gpu.mcla_gpu_rt_gi_bounces;
constinit inline auto& mcla_gpu_rt_gi_reuse_coarse_probes = g_gpu.mcla_gpu_rt_gi_reuse_coarse_probes;
constinit inline auto& mcla_gpu_rt_gi_field_schedule = g_gpu.mcla_gpu_rt_gi_field_schedule;
constinit inline auto& mcla_gpu_rt_gi_short_refresh_rays = g_gpu.mcla_gpu_rt_gi_short_refresh_rays;
constinit inline auto& mcla_gpu_rt_gi_quarter_lookup = g_gpu.mcla_gpu_rt_gi_quarter_lookup;
constinit inline auto& mcla_gpu_rt_gi_fast_lookup_apply = g_gpu.mcla_gpu_rt_gi_fast_lookup_apply;
constinit inline auto& mcla_gpu_rt_gi_dry_run = g_gpu.mcla_gpu_rt_gi_dry_run;
constinit inline auto& mcla_gpu_gi_cabin = g_gpu.mcla_gpu_gi_cabin;
constinit inline auto& mcla_gpu_gi_cabin_rig = g_gpu.mcla_gpu_gi_cabin_rig;
constinit inline auto& mcla_gpu_ssr_strength = g_gpu.mcla_gpu_ssr_strength;
constinit inline auto& mcla_gpu_ssr_min_smooth = g_gpu.mcla_gpu_ssr_min_smooth;
constinit inline auto& mcla_gpu_ssr_stub = g_gpu.mcla_gpu_ssr_stub;
constinit inline auto& mcla_gpu_ssr_wet = g_gpu.mcla_gpu_ssr_wet;
constinit inline auto& mcla_gpu_ssr_history = g_gpu.mcla_gpu_ssr_history;
constinit inline auto& mcla_gpu_ssr_fallback = g_gpu.mcla_gpu_ssr_fallback;
constinit inline auto& mcla_gpu_ssr_vehicle_rows = g_gpu.mcla_gpu_ssr_vehicle_rows;
constinit inline auto& mcla_gpu_ssr_rt = g_gpu.mcla_gpu_ssr_rt;
constinit inline auto& mcla_gpu_ssr_rt_single_ray = g_gpu.mcla_gpu_ssr_rt_single_ray;
constinit inline auto& mcla_gpu_ssr_rt_sky_miss = g_gpu.mcla_gpu_ssr_rt_sky_miss;
constinit inline auto& mcla_gpu_ssr_rt_screen_proxy = g_gpu.mcla_gpu_ssr_rt_screen_proxy;
constinit inline auto& mcla_gpu_ssr_rt_probe_misses = g_gpu.mcla_gpu_ssr_rt_probe_misses;
constinit inline auto& mcla_gpu_ssr_rt_cars = g_gpu.mcla_gpu_ssr_rt_cars;
constinit inline auto& mcla_gpu_ray_regen_road = g_gpu.mcla_gpu_ray_regen_road;
constinit inline auto& mcla_gpu_rt_denoise = g_gpu.mcla_gpu_rt_denoise;
constinit inline auto& mcla_gpu_rt_denoise_v2 = g_gpu.mcla_gpu_rt_denoise_v2;
constinit inline auto& mcla_gpu_ssr_blue_noise = g_gpu.mcla_gpu_ssr_blue_noise;
constinit inline auto& mcla_gpu_specular_occlusion = g_gpu.mcla_gpu_specular_occlusion;
constinit inline auto& mcla_gpu_city_rt_shadow_selective = g_gpu.mcla_gpu_city_rt_shadow_selective;
constinit inline auto& mcla_gpu_ssr_classify = g_gpu.mcla_gpu_ssr_classify;
constinit inline auto& mcla_gpu_ssr_handoff = g_gpu.mcla_gpu_ssr_handoff;
constinit inline auto& mcla_gpu_ssr_resolve = g_gpu.mcla_gpu_ssr_resolve;
constinit inline auto& mcla_gpu_ssr_sparkle_resolve = g_gpu.mcla_gpu_ssr_sparkle_resolve;
constinit inline auto& mcla_gpu_ssr_surface_history = g_gpu.mcla_gpu_ssr_surface_history;
constinit inline auto& mcla_gpu_ghost_log_interval = g_gpu.mcla_gpu_ghost_log_interval;
constinit inline auto& mcla_gpu_glow_neutral = g_gpu.mcla_gpu_glow_neutral;
constinit inline auto& mcla_gpu_glow_visibility = g_gpu.mcla_gpu_glow_visibility;
constinit inline auto& mcla_gpu_gpu_based_validation = g_gpu.mcla_gpu_gpu_based_validation;
constinit inline auto& mcla_gpu_hdr = g_gpu.mcla_gpu_hdr;
constinit inline auto& mcla_gpu_hdr_compose_in_present = g_gpu.mcla_gpu_hdr_compose_in_present;
constinit inline auto& mcla_gpu_hdr_highlights = g_gpu.mcla_gpu_hdr_highlights;
constinit inline auto& mcla_gpu_tone_mapper = g_gpu.mcla_gpu_tone_mapper;
constinit inline auto& mcla_gpu_hdr_layers_view = g_gpu.mcla_gpu_hdr_layers_view;
constinit inline auto& mcla_gpu_hdr_paper_white_nits = g_gpu.mcla_gpu_hdr_paper_white_nits;
constinit inline auto& mcla_gpu_hdr_peak_nits = g_gpu.mcla_gpu_hdr_peak_nits;
constinit inline auto& mcla_gpu_hdr_test_pattern = g_gpu.mcla_gpu_hdr_test_pattern;
constinit inline auto& mcla_gpu_headlight_cone = g_gpu.mcla_gpu_headlight_cone;
constinit inline auto& mcla_gpu_headlight_edge = g_gpu.mcla_gpu_headlight_edge;
constinit inline auto& mcla_gpu_headlight_log = g_gpu.mcla_gpu_headlight_log;
constinit inline auto& mcla_gpu_headlight_night = g_gpu.mcla_gpu_headlight_night;
constinit inline auto& mcla_gpu_headlight_range = g_gpu.mcla_gpu_headlight_range;
constinit inline auto& mcla_gpu_headlight_shoulder = g_gpu.mcla_gpu_headlight_shoulder;
constinit inline auto& mcla_gpu_headlight_strength = g_gpu.mcla_gpu_headlight_strength;
constinit inline auto& mcla_gpu_headlight_vehicle_response = g_gpu.mcla_gpu_headlight_vehicle_response;
constinit inline auto& mcla_gpu_headlights = g_gpu.mcla_gpu_headlights;
constinit inline auto& mcla_gpu_neon_light = g_gpu.mcla_gpu_neon_light;
constinit inline auto& mcla_gpu_light_bounce = g_gpu.mcla_gpu_light_bounce;
constinit inline auto& mcla_gpu_lock_ahead_verify = g_gpu.mcla_gpu_lock_ahead_verify;
constinit inline auto& mcla_gpu_lock_dump = g_gpu.mcla_gpu_lock_dump;
constinit inline auto& mcla_gpu_low_latency = g_gpu.mcla_gpu_low_latency;
constinit inline auto& mcla_gpu_luminance_scale_fix = g_gpu.mcla_gpu_luminance_scale_fix;
constinit inline auto& mcla_gpu_memory_census = g_gpu.mcla_gpu_memory_census;
constinit inline auto& mcla_gpu_mirror_class = g_gpu.mcla_gpu_mirror_class;
constinit inline auto& mcla_gpu_mirror_glass = g_gpu.mcla_gpu_mirror_glass;
constinit inline auto& mcla_gpu_mirror_overlay = g_gpu.mcla_gpu_mirror_overlay;
constinit inline auto& mcla_gpu_mirror_view = g_gpu.mcla_gpu_mirror_view;
constinit inline auto& mcla_gpu_mirror_view_t0 = g_gpu.mcla_gpu_mirror_view_t0;
constinit inline auto& mcla_gpu_msaa = g_gpu.mcla_gpu_msaa;
constinit inline auto& mcla_gpu_msaa_with_upscaler = g_gpu.mcla_gpu_msaa_with_upscaler;
constinit inline auto& mcla_gpu_noise_resolve_contact = g_gpu.mcla_gpu_noise_resolve_contact;
constinit inline auto& mcla_gpu_noise_resolve_shafts = g_gpu.mcla_gpu_noise_resolve_shafts;
constinit inline auto& mcla_gpu_noise_resolve_cone = g_gpu.mcla_gpu_noise_resolve_cone;
constinit inline auto& mcla_gpu_noise_blue = g_gpu.mcla_gpu_noise_blue;
constinit inline auto& mcla_gpu_noise_held = g_gpu.mcla_gpu_noise_held;
constinit inline auto& mcla_gpu_noise_resolve_no_upscaler = g_gpu.mcla_gpu_noise_resolve_no_upscaler;
constinit inline auto& mcla_gpu_rtao_rays = g_gpu.mcla_gpu_rtao_rays;
constinit inline auto& mcla_gpu_rtao_reach = g_gpu.mcla_gpu_rtao_reach;
constinit inline auto& mcla_gpu_rtao_range = g_gpu.mcla_gpu_rtao_range;
constinit inline auto& mcla_gpu_rtao_scale = g_gpu.mcla_gpu_rtao_scale;
constinit inline auto& mcla_gpu_rtao_quarter_at_4k = g_gpu.mcla_gpu_rtao_quarter_at_4k;
constinit inline auto& mcla_gpu_rtao_reuse_trace_validity = g_gpu.mcla_gpu_rtao_reuse_trace_validity;
constinit inline auto& mcla_gpu_rtao_alpha = g_gpu.mcla_gpu_rtao_alpha;
constinit inline auto& mcla_gpu_rtao_screen = g_gpu.mcla_gpu_rtao_screen;
constinit inline auto& mcla_gpu_rtao_interior = g_gpu.mcla_gpu_rtao_interior;
constinit inline auto& mcla_gpu_rtao_check = g_gpu.mcla_gpu_rtao_check;
constinit inline auto& mcla_gpu_rtao_view = g_gpu.mcla_gpu_rtao_view;
constinit inline auto& mcla_gpu_rtao_blend_car = g_gpu.mcla_gpu_rtao_blend_car;
constinit inline auto& mcla_gpu_rt_lights = g_gpu.mcla_gpu_rt_lights;
constinit inline auto& mcla_gpu_rt_lights_history_free = g_gpu.mcla_gpu_rt_lights_history_free;
constinit inline auto& mcla_gpu_nrd_fault_every = g_gpu.mcla_gpu_nrd_fault_every;
constinit inline auto& mcla_gpu_nrd_fault_burst = g_gpu.mcla_gpu_nrd_fault_burst;
constinit inline auto& mcla_gpu_rt_lights_k = g_gpu.mcla_gpu_rt_lights_k;
constinit inline auto& mcla_gpu_rt_lights_radius = g_gpu.mcla_gpu_rt_lights_radius;
constinit inline auto& mcla_gpu_rt_lights_rays = g_gpu.mcla_gpu_rt_lights_rays;
constinit inline auto& mcla_gpu_rt_lights_view = g_gpu.mcla_gpu_rt_lights_view;
constinit inline auto& mcla_gpu_rt_lights_check = g_gpu.mcla_gpu_rt_lights_check;
constinit inline auto& mcla_gpu_rt_lights_scale = g_gpu.mcla_gpu_rt_lights_scale;
constinit inline auto& mcla_gpu_rt_lights_lamp_slot = g_gpu.mcla_gpu_rt_lights_lamp_slot;
constinit inline auto& mcla_gpu_rtao_history = g_gpu.mcla_gpu_rtao_history;
constinit inline auto& mcla_gpu_rtao_denoise = g_gpu.mcla_gpu_rtao_denoise;
constinit inline auto& mcla_gpu_rtao_spatial_resolve = g_gpu.mcla_gpu_rtao_spatial_resolve;
constinit inline auto& mcla_gpu_rtao_cabin_guide = g_gpu.mcla_gpu_rtao_cabin_guide;
constinit inline auto& mcla_gpu_rtao_raw_scale = g_gpu.mcla_gpu_rtao_raw_scale;
constinit inline auto& mcla_gpu_object_names = g_gpu.mcla_gpu_object_names;
constinit inline auto& mcla_gpu_draw_timing = g_gpu.mcla_gpu_draw_timing;
constinit inline auto& mcla_gpu_frame_timing = g_gpu.mcla_gpu_frame_timing;
constinit inline auto& mcla_gpu_metal_frame_log = g_gpu.mcla_gpu_metal_frame_log;
constinit inline auto& mcla_gpu_metal_hitch_stack = g_gpu.mcla_gpu_metal_hitch_stack;
constinit inline auto& mcla_gpu_metal_hitch_plant = g_gpu.mcla_gpu_metal_hitch_plant;
constinit inline auto& mcla_gpu_mirror_census = g_gpu.mcla_gpu_mirror_census;
constinit inline auto& mcla_gpu_gate_unused_rt_scene = g_gpu.mcla_gpu_gate_unused_rt_scene;
constinit inline auto& mcla_gpu_skip_identity_bloom = g_gpu.mcla_gpu_skip_identity_bloom;
constinit inline auto& mcla_gpu_pass_timing = g_gpu.mcla_gpu_pass_timing;
constinit inline auto& mcla_gpu_pass_timing_frames = g_gpu.mcla_gpu_pass_timing_frames;
constinit inline auto& mcla_gpu_shadow_ledger = g_gpu.mcla_gpu_shadow_ledger;
constinit inline auto& mcla_gpu_shadow_schedule = g_gpu.mcla_gpu_shadow_schedule;
constinit inline auto& mcla_gpu_car_shadow_reuse = g_gpu.mcla_gpu_car_shadow_reuse;
constinit inline auto& mcla_gpu_light_shadow_bands = g_gpu.mcla_gpu_light_shadow_bands;
constinit inline auto& mcla_gpu_shadow_stable_fit = g_gpu.mcla_gpu_shadow_stable_fit;
constinit inline auto& mcla_gpu_shadow_visible_far = g_gpu.mcla_gpu_shadow_visible_far;
constinit inline auto& mcla_gpu_shadow_filter_early_out = g_gpu.mcla_gpu_shadow_filter_early_out;
constinit inline auto& mcla_gpu_traffic_shadows_reach = g_gpu.mcla_gpu_traffic_shadows_reach;
constinit inline auto& mcla_gpu_motion_blur_log = g_gpu.mcla_gpu_motion_blur_log;
constinit inline auto& mcla_gpu_pause_car_blur_fix = g_gpu.mcla_gpu_pause_car_blur_fix;
constinit inline auto& mcla_gpu_pause_car_blur_keep = g_gpu.mcla_gpu_pause_car_blur_keep;
constinit inline auto& mcla_gpu_pause_car_blur_steady = g_gpu.mcla_gpu_pause_car_blur_steady;
constinit inline auto& mcla_gpu_pause_vehicle_vectors = g_gpu.mcla_gpu_pause_vehicle_vectors;
constinit inline auto& mcla_gpu_garage_fx = g_gpu.mcla_gpu_garage_fx;
constinit inline auto& mcla_gpu_pause_world_fx = g_gpu.mcla_gpu_pause_world_fx;
constinit inline auto& mcla_gpu_online_view_legacy = g_gpu.mcla_gpu_online_view_legacy;
constinit inline auto& mcla_gpu_perf_markers = g_gpu.mcla_gpu_perf_markers;
constinit inline auto& mcla_gpu_perf_markers_level = g_gpu.mcla_gpu_perf_markers_level;
constinit inline auto& mcla_gpu_pipeline_warm = g_gpu.mcla_gpu_pipeline_warm;
constinit inline auto& mcla_gpu_pipeline_trace = g_gpu.mcla_gpu_pipeline_trace;
constinit inline auto& mcla_gpu_ui_sharp_background = g_gpu.mcla_gpu_ui_sharp_background;
constinit inline auto& mcla_gpu_pipeline_cache = g_gpu.mcla_gpu_pipeline_cache;
constinit inline auto& mcla_gpu_vulkan_pipeline_cache = g_gpu.mcla_gpu_vulkan_pipeline_cache;
constinit inline auto& mcla_gpu_present_dither = g_gpu.mcla_gpu_present_dither;
constinit inline auto& mcla_gpu_present_release = g_gpu.mcla_gpu_present_release;
constinit inline auto& mcla_gpu_present_release_check = g_gpu.mcla_gpu_present_release_check;
constinit inline auto& mcla_gpu_present_wait = g_gpu.mcla_gpu_present_wait;
constinit inline auto& mcla_gpu_preset = g_gpu.mcla_gpu_preset;
constinit inline auto& mcla_gpu_preset_from = g_gpu.mcla_gpu_preset_from;
constinit inline auto& mcla_gpu_process_memory_log = g_gpu.mcla_gpu_process_memory_log;
constinit inline auto& mcla_gpu_readable_cache = g_gpu.mcla_gpu_readable_cache;
constinit inline auto& mcla_gpu_readable_cache_check = g_gpu.mcla_gpu_readable_cache_check;
constinit inline auto& mcla_gpu_reflection_marker = g_gpu.mcla_gpu_reflection_marker;
constinit inline auto& mcla_gpu_reflection_resolution = g_gpu.mcla_gpu_reflection_resolution;
constinit inline auto& mcla_gpu_reflection_scale = g_gpu.mcla_gpu_reflection_scale;
constinit inline auto& mcla_gpu_road_mirror_blur = g_gpu.mcla_gpu_road_mirror_blur;
constinit inline auto& mcla_gpu_resolution_scale = g_gpu.mcla_gpu_resolution_scale;
constinit inline auto& mcla_gpu_resolve_texture_copy = g_gpu.mcla_gpu_resolve_texture_copy;
constinit inline auto& mcla_gpu_resolve_7e3_ceiling = g_gpu.mcla_gpu_resolve_7e3_ceiling;
constinit inline auto& mcla_gpu_resolve_fill_half_pixel = g_gpu.mcla_gpu_resolve_fill_half_pixel;
constinit inline auto& mcla_gpu_resolve_memory_check = g_gpu.mcla_gpu_resolve_memory_check;
constinit inline auto& mcla_gpu_resolve_memory_encode_delay = g_gpu.mcla_gpu_resolve_memory_encode_delay;
constinit inline auto& mcla_gpu_road_reflection_cars_test = g_gpu.mcla_gpu_road_reflection_cars_test;
constinit inline auto& mcla_gpu_scale_depth_bias = g_gpu.mcla_gpu_scale_depth_bias;
constinit inline auto& mcla_gpu_scene_extra_bias = g_gpu.mcla_gpu_scene_extra_bias;
constinit inline auto& mcla_gpu_fetch_memo_raw = g_gpu.mcla_gpu_fetch_memo_raw;
constinit inline auto& mcla_gpu_resolve_layout_memo = g_gpu.mcla_gpu_resolve_layout_memo;
constinit inline auto& mcla_gpu_rt_descriptor_memo = g_gpu.mcla_gpu_rt_descriptor_memo;
constinit inline auto& mcla_gpu_batch_constant_banks = g_gpu.mcla_gpu_batch_constant_banks;
constinit inline auto& mcla_gpu_cpu_timing = g_gpu.mcla_gpu_cpu_timing;
constinit inline auto& mcla_gpu_scene_profile = g_gpu.mcla_gpu_scene_profile;
constinit inline auto& mcla_gpu_target_sig = g_gpu.mcla_gpu_target_sig;
constinit inline auto& mcla_gpu_layout_two_way = g_gpu.mcla_gpu_layout_two_way;
constinit inline auto& mcla_gpu_shader_memo_check = g_gpu.mcla_gpu_shader_memo_check;
constinit inline auto& mcla_gpu_shadow_filter = g_gpu.mcla_gpu_shadow_filter;
constinit inline auto& mcla_gpu_shadow_filter_pcf = g_gpu.mcla_gpu_shadow_filter_pcf;
constinit inline auto& mcla_gpu_shadow_filter_radius = g_gpu.mcla_gpu_shadow_filter_radius;
constinit inline auto& mcla_gpu_shadow_filter_sun = g_gpu.mcla_gpu_shadow_filter_sun;
constinit inline auto& mcla_gpu_shadow_filter_taps = g_gpu.mcla_gpu_shadow_filter_taps;
constinit inline auto& mcla_gpu_shadow_resolution = g_gpu.mcla_gpu_shadow_resolution;
constinit inline auto& mcla_gpu_side_mirrors = g_gpu.mcla_gpu_side_mirrors;
constinit inline auto& mcla_gpu_skip_shaders = g_gpu.mcla_gpu_skip_shaders;
constinit inline auto& mcla_gpu_split = g_gpu.mcla_gpu_split;
constinit inline auto& mcla_gpu_split_effects = g_gpu.mcla_gpu_split_effects;
constinit inline auto& mcla_gpu_ssgi = g_gpu.mcla_gpu_ssgi;
constinit inline auto& mcla_gpu_ssgi_clamp = g_gpu.mcla_gpu_ssgi_clamp;
constinit inline auto& mcla_gpu_ssgi_far_steps = g_gpu.mcla_gpu_ssgi_far_steps;
constinit inline auto& mcla_gpu_ssgi_quarter = g_gpu.mcla_gpu_ssgi_quarter;
constinit inline auto& mcla_gpu_ssgi_half = g_gpu.mcla_gpu_ssgi_half;
constinit inline auto& mcla_gpu_ssgi_fast_gather = g_gpu.mcla_gpu_ssgi_fast_gather;
constinit inline auto& mcla_gpu_ssgi_fast_filter_plane = g_gpu.mcla_gpu_ssgi_fast_filter_plane;
constinit inline auto& mcla_gpu_ssgi_lights = g_gpu.mcla_gpu_ssgi_lights;
constinit inline auto& mcla_gpu_ssgi_lights_gain = g_gpu.mcla_gpu_ssgi_lights_gain;
constinit inline auto& mcla_gpu_ssgi_lights_floor = g_gpu.mcla_gpu_ssgi_lights_floor;
constinit inline auto& mcla_gpu_ssgi_intensity = g_gpu.mcla_gpu_ssgi_intensity;
constinit inline auto& mcla_gpu_ssgi_low = g_gpu.mcla_gpu_ssgi_low;
constinit inline auto& mcla_gpu_ssgi_radius = g_gpu.mcla_gpu_ssgi_radius;
constinit inline auto& mcla_gpu_ssgi_cabin_samples = g_gpu.mcla_gpu_ssgi_cabin_samples;
constinit inline auto& mcla_gpu_ssgi_reach = g_gpu.mcla_gpu_ssgi_reach;
constinit inline auto& mcla_gpu_ssgi_strength = g_gpu.mcla_gpu_ssgi_strength;
constinit inline auto& mcla_gpu_ssgi_test = g_gpu.mcla_gpu_ssgi_test;
constinit inline auto& mcla_gpu_ssgi_test_atrous = g_gpu.mcla_gpu_ssgi_test_atrous;
constinit inline auto& mcla_gpu_ssgi_test_clamp = g_gpu.mcla_gpu_ssgi_test_clamp;
constinit inline auto& mcla_gpu_ssgi_test_facing = g_gpu.mcla_gpu_ssgi_test_facing;
constinit inline auto& mcla_gpu_ssgi_test_history = g_gpu.mcla_gpu_ssgi_test_history;
constinit inline auto& mcla_gpu_ssgi_test_history_clamp = g_gpu.mcla_gpu_ssgi_test_history_clamp;
constinit inline auto& mcla_gpu_ssgi_test_thickness = g_gpu.mcla_gpu_ssgi_test_thickness;
constinit inline auto& mcla_gpu_ssgi_test_view = g_gpu.mcla_gpu_ssgi_test_view;
constinit inline auto& mcla_gpu_ssgi_test_view_gain = g_gpu.mcla_gpu_ssgi_test_view_gain;
constinit inline auto& mcla_gpu_ssgi_view = g_gpu.mcla_gpu_ssgi_view;
constinit inline auto& mcla_gpu_sun_shafts = g_gpu.mcla_gpu_sun_shafts;
constinit inline auto& mcla_gpu_sun_shafts_cap = g_gpu.mcla_gpu_sun_shafts_cap;
constinit inline auto& mcla_gpu_sun_shafts_census = g_gpu.mcla_gpu_sun_shafts_census;
constinit inline auto& mcla_gpu_sun_shafts_density = g_gpu.mcla_gpu_sun_shafts_density;
constinit inline auto& mcla_gpu_sun_shafts_early = g_gpu.mcla_gpu_sun_shafts_early;
constinit inline auto& mcla_gpu_sun_shafts_intensity = g_gpu.mcla_gpu_sun_shafts_intensity;
constinit inline auto& mcla_gpu_sun_shafts_sky_depth = g_gpu.mcla_gpu_sun_shafts_sky_depth;
constinit inline auto& mcla_gpu_sun_shafts_steps = g_gpu.mcla_gpu_sun_shafts_steps;
constinit inline auto& mcla_gpu_sun_shafts_threshold = g_gpu.mcla_gpu_sun_shafts_threshold;
constinit inline auto& mcla_gpu_sun_shafts_view = g_gpu.mcla_gpu_sun_shafts_view;
constinit inline auto& mcla_gpu_sync_builds = g_gpu.mcla_gpu_sync_builds;
constinit inline auto& mcla_gpu_clouds = g_gpu.mcla_gpu_clouds;
constinit inline auto& mcla_gpu_pbr_sky = g_gpu.mcla_gpu_pbr_sky;
constinit inline auto& mcla_gpu_volumetrics = g_gpu.mcla_gpu_volumetrics;
constinit inline auto& mcla_gpu_vol_census = g_gpu.mcla_gpu_vol_census;
constinit inline auto& mcla_gpu_vol_keep_cones = g_gpu.mcla_gpu_vol_keep_cones;
constinit inline auto& mcla_gpu_vol_density = g_gpu.mcla_gpu_vol_density;
constinit inline auto& mcla_gpu_vol_ground_height = g_gpu.mcla_gpu_vol_ground_height;
constinit inline auto& mcla_gpu_vol_ground_strength = g_gpu.mcla_gpu_vol_ground_strength;
constinit inline auto& mcla_gpu_vol_noise = g_gpu.mcla_gpu_vol_noise;
constinit inline auto& mcla_gpu_vol_wind = g_gpu.mcla_gpu_vol_wind;
constinit inline auto& mcla_gpu_vol_g_sun = g_gpu.mcla_gpu_vol_g_sun;
constinit inline auto& mcla_gpu_vol_g_lamp = g_gpu.mcla_gpu_vol_g_lamp;
constinit inline auto& mcla_gpu_vol_g_head = g_gpu.mcla_gpu_vol_g_head;
constinit inline auto& mcla_gpu_vol_lamp_strength = g_gpu.mcla_gpu_vol_lamp_strength;
constinit inline auto& mcla_gpu_vol_head_strength = g_gpu.mcla_gpu_vol_head_strength;
constinit inline auto& mcla_gpu_vol_rain_scatter = g_gpu.mcla_gpu_vol_rain_scatter;
constinit inline auto& mcla_gpu_vol_sun_strength = g_gpu.mcla_gpu_vol_sun_strength;
constinit inline auto& mcla_gpu_vol_extinction = g_gpu.mcla_gpu_vol_extinction;
constinit inline auto& mcla_gpu_vol_far = g_gpu.mcla_gpu_vol_far;
constinit inline auto& mcla_gpu_atmosphere_merge = g_gpu.mcla_gpu_atmosphere_merge;
constinit inline auto& mcla_gpu_atmosphere_menu_views = g_gpu.mcla_gpu_atmosphere_menu_views;
constinit inline auto& mcla_gpu_vol_amortize = g_gpu.mcla_gpu_vol_amortize;
constinit inline auto& mcla_gpu_vol_history_medium = g_gpu.mcla_gpu_vol_history_medium;
constinit inline auto& mcla_gpu_vol_near = g_gpu.mcla_gpu_vol_near;
constinit inline auto& mcla_gpu_vol_temporal = g_gpu.mcla_gpu_vol_temporal;
constinit inline auto& mcla_gpu_vol_early = g_gpu.mcla_gpu_vol_early;
constinit inline auto& mcla_gpu_vol_test = g_gpu.mcla_gpu_vol_test;
constinit inline auto& mcla_gpu_vol_inputs = g_gpu.mcla_gpu_vol_inputs;
constinit inline auto& mcla_gpu_vol_lamp_limit = g_gpu.mcla_gpu_vol_lamp_limit;
constinit inline auto& mcla_gpu_vol_stable = g_gpu.mcla_gpu_vol_stable;
constinit inline auto& mcla_gpu_vol_view = g_gpu.mcla_gpu_vol_view;
constinit inline auto& mcla_gpu_lights_census = g_gpu.mcla_gpu_lights_census;
constinit inline auto& mcla_gpu_local_lights = g_gpu.mcla_gpu_local_lights;
constinit inline auto& mcla_gpu_local_lights_sources = g_gpu.mcla_gpu_local_lights_sources;
constinit inline auto& mcla_gpu_local_lights_ab = g_gpu.mcla_gpu_local_lights_ab;
constinit inline auto& mcla_gpu_local_lights_gain = g_gpu.mcla_gpu_local_lights_gain;
constinit inline auto& mcla_gpu_local_lights_car_gain = g_gpu.mcla_gpu_local_lights_car_gain;
constinit inline auto& mcla_gpu_neon_light_gain = g_gpu.mcla_gpu_neon_light_gain;
constinit inline auto& mcla_gpu_neon_light_reach = g_gpu.mcla_gpu_neon_light_reach;
constinit inline auto& mcla_gpu_neon_light_tuned = g_gpu.mcla_gpu_neon_light_tuned;
constinit inline auto& mcla_gpu_local_lights_cost_off = g_gpu.mcla_gpu_local_lights_cost_off;
constinit inline auto& mcla_gpu_light_composite = g_gpu.mcla_gpu_light_composite;
constinit inline auto& mcla_gpu_local_lights_depth_bound = g_gpu.mcla_gpu_local_lights_depth_bound;
constinit inline auto& mcla_gpu_local_lights_reach_mask = g_gpu.mcla_gpu_local_lights_reach_mask;
constinit inline auto& mcla_gpu_local_lights_sphere_scissor = g_gpu.mcla_gpu_local_lights_sphere_scissor;
constinit inline auto& mcla_gpu_pbr = g_gpu.mcla_gpu_pbr;
constinit inline auto& mcla_gpu_neon_contact = g_gpu.mcla_gpu_neon_contact;
constinit inline auto& mcla_gpu_neon_cabin_rule_off = g_gpu.mcla_gpu_neon_cabin_rule_off;
constinit inline auto& mcla_gpu_gi_bounce_headlights = g_gpu.mcla_gpu_gi_bounce_headlights;
constinit inline auto& mcla_gpu_gi_bounce_neon = g_gpu.mcla_gpu_gi_bounce_neon;
constinit inline auto& mcla_gpu_gi_bounce_rear = g_gpu.mcla_gpu_gi_bounce_rear;
constinit inline auto& mcla_gpu_gi_bounce_other = g_gpu.mcla_gpu_gi_bounce_other;
constinit inline auto& mcla_gpu_lamp_shadows = g_gpu.mcla_gpu_lamp_shadows;
constinit inline auto& mcla_gpu_lamp_shadows_mode = g_gpu.mcla_gpu_lamp_shadows_mode;
constinit inline auto& mcla_gpu_lamp_shadows_view = g_gpu.mcla_gpu_lamp_shadows_view;
constinit inline auto& mcla_gpu_lamp_shadows_lamps = g_gpu.mcla_gpu_lamp_shadows_lamps;
constinit inline auto& mcla_gpu_lamp_shadows_cache = g_gpu.mcla_gpu_lamp_shadows_cache;
constinit inline auto& mcla_gpu_headlight_pass = g_gpu.mcla_gpu_headlight_pass;
constinit inline auto& mcla_gpu_headlight_pass_keep_forward = g_gpu.mcla_gpu_headlight_pass_keep_forward;
constinit inline auto& mcla_gpu_light_pick = g_gpu.mcla_gpu_light_pick;
constinit inline auto& mcla_gpu_light_pick_record = g_gpu.mcla_gpu_light_pick_record;
constinit inline auto& mcla_gpu_light_frame = g_gpu.mcla_gpu_light_frame;
constinit inline auto& mcla_gpu_temporal_jitter_hold = g_gpu.mcla_gpu_temporal_jitter_hold;
constinit inline auto& mcla_gpu_texture_decode_selftest = g_gpu.mcla_gpu_texture_decode_selftest;
constinit inline auto& mcla_gpu_cpu_decompress = g_gpu.mcla_gpu_cpu_decompress;
constinit inline auto& mcla_gpu_alpha_floor_coarse = g_gpu.mcla_gpu_alpha_floor_coarse;
constinit inline auto& mcla_gpu_discard_new_targets = g_gpu.mcla_gpu_discard_new_targets;
constinit inline auto& mcla_gpu_d3d12_own_textures = g_gpu.mcla_gpu_d3d12_own_textures;
constinit inline auto& mcla_gpu_cutout_test = g_gpu.mcla_gpu_cutout_test;
constinit inline auto& mcla_gpu_cutout_leave_out = g_gpu.mcla_gpu_cutout_leave_out;
constinit inline auto& mcla_gpu_cutout_late_depth = g_gpu.mcla_gpu_cutout_late_depth;
constinit inline auto& mcla_gpu_cutout_magenta = g_gpu.mcla_gpu_cutout_magenta;
constinit inline auto& mcla_gpu_d3d12_no_mips = g_gpu.mcla_gpu_d3d12_no_mips;
constinit inline auto& mcla_gpu_d3d12_static_depth_bias = g_gpu.mcla_gpu_d3d12_static_depth_bias;
constinit inline auto& mcla_gpu_d3d12_compare_all = g_gpu.mcla_gpu_d3d12_compare_all;
constinit inline auto& mcla_gpu_texture_decode_threads = g_gpu.mcla_gpu_texture_decode_threads;
constinit inline auto& mcla_gpu_texture_decode_job_wake = g_gpu.mcla_gpu_texture_decode_job_wake;
constinit inline auto& mcla_gpu_texture_decode_verify = g_gpu.mcla_gpu_texture_decode_verify;
constinit inline auto& mcla_gpu_texture_dump = g_gpu.mcla_gpu_texture_dump;
constinit inline auto& mcla_gpu_trace_count = g_gpu.mcla_gpu_trace_count;
constinit inline auto& mcla_gpu_trace_frame = g_gpu.mcla_gpu_trace_frame;
constinit inline auto& mcla_gpu_traffic_shadows = g_gpu.mcla_gpu_traffic_shadows;
constinit inline auto& mcla_gpu_traffic_shadows_cars = g_gpu.mcla_gpu_traffic_shadows_cars;
constinit inline auto& mcla_gpu_traffic_shadows_cascades = g_gpu.mcla_gpu_traffic_shadows_cascades;
constinit inline auto& mcla_gpu_traffic_shadows_log = g_gpu.mcla_gpu_traffic_shadows_log;
constinit inline auto& mcla_gpu_traffic_shadows_radius = g_gpu.mcla_gpu_traffic_shadows_radius;
constinit inline auto& mcla_gpu_traffic_shadows_rotation = g_gpu.mcla_gpu_traffic_shadows_rotation;
constinit inline auto& mcla_gpu_upscaler = g_gpu.mcla_gpu_upscaler;
constinit inline auto& mcla_gpu_metalfx_mode = g_gpu.mcla_gpu_metalfx_mode;
constinit inline auto& mcla_gpu_xess_mode = g_gpu.mcla_gpu_xess_mode;
constinit inline auto& mcla_gpu_upscaler_lazy_load = g_gpu.mcla_gpu_upscaler_lazy_load;
constinit inline auto& mcla_gpu_upscaler_mask_test = g_gpu.mcla_gpu_upscaler_mask_test;
constinit inline auto& mcla_gpu_upscaler_inputs_lean = g_gpu.mcla_gpu_upscaler_inputs_lean;
constinit inline auto& mcla_gpu_upscaler_inputs_verify = g_gpu.mcla_gpu_upscaler_inputs_verify;
constinit inline auto& mcla_gpu_upscaler_masks = g_gpu.mcla_gpu_upscaler_masks;
constinit inline auto& mcla_gpu_upscaler_post_reads_output = g_gpu.mcla_gpu_upscaler_post_reads_output;
constinit inline auto& mcla_gpu_upscaler_sharpness = g_gpu.mcla_gpu_upscaler_sharpness;
constinit inline auto& mcla_gpu_upscaler_zero_jitter = g_gpu.mcla_gpu_upscaler_zero_jitter;
constinit inline auto& mcla_gpu_validate = g_gpu.mcla_gpu_validate;
constinit inline auto& mcla_gpu_verify_constants = g_gpu.mcla_gpu_verify_constants;
constinit inline auto& mcla_gpu_vram_budget_mb = g_gpu.mcla_gpu_vram_budget_mb;
constinit inline auto& mcla_gpu_vram_savings = g_gpu.mcla_gpu_vram_savings;
constinit inline auto& mcla_gpu_vram_log = g_gpu.mcla_gpu_vram_log;
constinit inline auto& mcla_gpu_vsync = g_gpu.mcla_gpu_vsync;
constinit inline auto& mcla_gpu_watch_base = g_gpu.mcla_gpu_watch_base;
constinit inline auto& mcla_gpu_watch_capture = g_gpu.mcla_gpu_watch_capture;
constinit inline auto& mcla_gpu_watch_size = g_gpu.mcla_gpu_watch_size;
constinit inline auto& mcla_gpu_work_17oct = g_gpu.mcla_gpu_work_17oct;
constinit inline auto& mcla_gpu_impostor_native_size = g_gpu.mcla_gpu_impostor_native_size;
constinit inline auto& mcla_ui_minimap_scale = g_gpu.mcla_ui_minimap_scale;
constinit inline auto& mcla_ui_sharp = g_gpu.mcla_ui_sharp;
constinit inline auto& mcla_ui_sharp_census = g_gpu.mcla_ui_sharp_census;
constinit inline auto& mcla_ui_sharp_strength = g_gpu.mcla_ui_sharp_strength;
constinit inline auto& precache_pipelines = g_gpu.precache_pipelines;
constinit inline auto& precache_pipelines_backend = g_gpu.precache_pipelines_backend;
constinit inline auto& precache_pipelines_force = g_gpu.precache_pipelines_force;
constinit inline auto& precache_pipelines_threads = g_gpu.precache_pipelines_threads;
constinit inline auto& shader_pack_dir = g_gpu.shader_pack_dir;
constinit inline auto& shader_pack_threads = g_gpu.shader_pack_threads;

}  // namespace larecomp::settings

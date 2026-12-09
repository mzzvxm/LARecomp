# Work with an agent in Director mode

Build and set up LARecomp as usual. From the checkout, run these commands with
your executable path and Python 3.10 or newer.

~~~sh
python -I -B tools/director/scene_tool.py launch --exe path/to/larecomp.exe
python -I -B tools/director/scene_tool.py slots --game-dir path/to
python -I -B tools/director/scene_tool.py cmd help --game-dir path/to
~~~

Launch leaves the game running. Enter free roam before previewing or rendering.
Use `--scene FILE` at launch to arm a scene, or load it later from the panel.

To launch with a disposable profile, create a separate user data directory and
TOML configuration file, then point the tool at those paths and your installed
game data.

~~~sh
python -I -B tools/director/scene_tool.py launch --exe path/to/larecomp.exe --game-data-root "path/to/Game Data" --user-data-root "path/to/Disposable Profile" --config-file "path/to/Disposable Profile/test settings.toml"
~~~

All three paths must exist when supplied. Relative paths are resolved from the
directory where you run the tool. Omitted options use the game's defaults.

The game writes `director.json` beside the executable by default. Launch puts
logs and captures under `director-work/` there. Use `--info-file` to choose a
writable location for the connection file and `--work-dir` to place the logs
and captures there too. Launch prints the absolute connection file path, also
available as `info` in the JSON output. Pass that path to `--attach`.

~~~sh
python -I -B tools/director/scene_tool.py launch --exe path/to/larecomp.exe --info-file "path/to/test run/connection.json" --work-dir "path/to/test run"
python -I -B tools/director/scene_tool.py cmd help --attach "path/to/test run/connection.json"
~~~

If you start the game yourself, add `--mcla_director=true --mcla_director_info=director.json`.
The tools search the current directory and `--game-dir` for `director.json`.
You can also pass its directory to `--attach`. Keep the file and token local.

Point the agent at this folder, the [scene authoring guide](../../documentation/SCENE-AUTHORING.md)
and the [Director protocol](../../documentation/DIRECTOR-PROTOCOL.md).

- **You lead in the panel.** Open it with Ctrl+F12 or DEBUG > TOOLS > DIRECTOR PANEL.
  Frame the camera, place cars and make timeline keys. Ask the agent to lint
  the saved scene or suggest edits.
- **The agent leads.** Have it edit the scene file so the game reloads it, or
  send `scene.propose` so you can review the change in the panel.
- **The agent works alone.** It can create a scene from a recipe, lint it, preview
  frames and render a take in the running game.

~~~sh
python -I -B tools/director/scene_tool.py new my-shot --recipe test-fixed-camera --dir path/to/director-work
python -I -B tools/director/scene_tool.py lint path/to/director-work/my-shot.scene
python -I -B tools/director/scene_tool.py preview path/to/director-work/my-shot.scene --game-dir path/to --from 7 --to 7.1 --max-shots 1
python -I -B tools/director/scene_tool.py render path/to/director-work/my-shot.scene --game-dir path/to --from 7 --to 8 --sink raw
~~~

Preview writes stills and `preview.json`. Pillow adds contact sheets, maps and
picture diffs when it is visible to Python. The `ffmpeg` and `png` render sinks
use the game's FFmpeg, normally from PATH. Choose it with
`launch --ffmpeg FILE` or the game's `mcla_capture_ffmpeg` setting.

## Drive a stock vehicle

In free roam, use `cars.list catalogue=true` and copy a name from `models`. Send
`car.player_model model=NAME` to drive it. The command replies after the game
reports the model ready. Send `car.player_model restore=true` to put back the
original garage car, or unload the active scene and let it restore the car.

Use `at 0 car player model NAME` in a scene. The optional `paint N` sets the
paint seed, using the same range of 0 to 9999 as a named spawn. For a run without
a scene, start the game with `--mcla_test_player_model=NAME`. This applies the
model once when free roam is ready. These changes use a session-only car config.

Build an optional atlas with `scene_tool.py atlas build --game GAME_DATA_DIR`.
Use the directory containing your own `xarchive_cache.rpf`. The result stays
under `~/.larecomp/director/atlas`. For another location outside the checkout,
use `--out` and pass the resulting atlas folder to `query --atlas DIR`.

Run all offline checks with `python -I -B tools/director/scene_tool.py selftest`.
The output labels the optional Pillow checks.

## Controller input

With the Director enabled, `input.hold` supplies controller input to the game
without requiring window focus. For example, hold D-pad Down for 160 ms or move
the left stick forward while squeezing the right trigger.

~~~sh
python -I -B tools/director/scene_tool.py cmd input.hold hold_ms=160 button=dpad_down --game-dir path/to
python -I -B tools/director/scene_tool.py cmd input.hold hold_ms=400 ly=32767 rt=128 --game-dir path/to
~~~

Pass `hold_ms` as a whole number from 1 to 60000 and supply at least one of
these fields.

| Argument | Values |
| --- | --- |
| `button` | `a`, `b`, `x`, `y`, `dpad_up`, `dpad_down`, `dpad_left`, `dpad_right`, `start`, `back`, `left_thumb`, `right_thumb`, `left_shoulder`, `right_shoulder`, `guide` |
| `lx`, `ly`, `rx`, `ry` | Left and right stick axes, integers from -32768 to 32767, with positive X to the right and positive Y up |
| `lt`, `rt` | Left and right triggers, integers from 0 (released) to 255 (fully pressed) |

The command adds the named button to the polled buttons and overrides the
supplied axes and triggers. Omitted fields keep the usual input. The hold lasts
at least the requested time and six successful polls of the first controller.
The next successful poll releases the synthetic input. A request during a hold
or before that release returns `accepted: false` and leaves the pending input
in place. An invalid argument returns `bad_args`. The existing
`input.press_start` takes no arguments and holds Start for at least 120 ms
and six successful polls. These inputs preserve the current input device's prompts.

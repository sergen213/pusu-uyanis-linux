"""Opt-in Vulkan water gameplay check: real footsteps and bullets on Enhanced water, no injected disturbances.

The game runs from a chapter start with its own camera. A fixed input script walks the player through the flooded
cell of askeri_us_1 (the chapter opens there, under its fade: --no-ui), looks down and fires at the water. Captures:
walking (rings round the feet), firing and rings (bullet rings and the original prt_bullet_water_01 splash); the log
counts the bodies standing in water and the disturbances the game emitted.
Run inside a private display; see docs/WATER.md.
"""
import argparse
import json
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

from PIL import Image
from ray_ao import ANCHOR

STATE = r"""
#include <string_view>
static int water_play_frames = -1;
"""
# Replaces the self-test keyboard hook: the script's keys, buttons and mouse for this update.
INPUT = r"""
            else if (water_play_frames >= 0) {
                const auto hold = [&](std::string_view action) {
                    const auto key = interface.binding(action);
                    if (key != SDL_SCANCODE_UNKNOWN) { replay.at(key) = 1; return; }
                    for (Uint32 mask = 1; mask; mask <<= 1)
                        if (interface.action_down(action, {}, mask)) { buttons |= mask; return; }
                    throw std::runtime_error("Unbound water play action: " + std::string(action));
                };
                const int f = water_play_frames - @TURNS@;
                if (f < 0) input.mouse_x += @TURN@;
                else if (f < @WALK@) hold("forward");
                if (f >= @WALK@ + 5 && f < @WALK@ + 20) input.mouse_y += @LOOK@;
                if (f >= @WALK@ + 25 && f < @WALK@ + 85 && f % 10 < 3) hold("fire");
            }
"""
PROBE = r"""
        {
            static SelfTest water_test;
            static int captures{};
            const auto* player = game.controlled_player();
            if (water_play_frames < 0) {
                if (!scene.level || !player || scene.tick_milliseconds < @START@) {
                    if (scene.tick_milliseconds > 240000) throw std::runtime_error("No gameplay control");
                } else {
                    test = &water_test;
                    water_play_frames = 0;
                    std::cerr << "Water device " << renderer.hardware().renderer << '\n';
                }
            }
            if (water_play_frames >= 0) {
                const int f = water_play_frames++ - @TURNS@;
                if (!player) {
                    if (f < @WALK@ + 25) throw std::runtime_error("Lost control before firing");
                    std::cerr << "Water play " << f << " no control\n";
                } else if (f % 5 == 0 || !scene.water_events.empty())
                    std::cerr << "Water play " << f << " pos " << player->position.x << ' ' << player->position.y << ' '
                              << player->position.z << " events " << scene.water_events.size() << " waders "
                              << scene.water_waders.size() << " particles " << scene.particles.size() << " weapon "
                              << int(player->weapon) << '\n';
                for (const auto& e : scene.water_events)
                    std::cerr << "Water event " << f << ' ' << e.position.x << ' ' << e.position.y << ' ' << e.position.z
                              << ' ' << e.strength << '\n';
                // Every scripted frame is drawn and presented here, outside the normal self-test bookkeeping.
                const bool strip = @STRIP@ > 0 && f >= 0 && f < @WALK@ - 3 && f % (@STRIP@ > 0 ? @STRIP@ : 1) == 0;
                const bool keep = strip || f == @WALK@ - 3 || f == @WALK@ + 40 || f == @WALK@ + 62;
                // A chapter's opening fade is interface: --no-ui leaves it out of the captures. --camera watches
                // the captures from a fixed point; the game itself keeps its own camera.
                auto view = scene;
                const float camera[6]{@CAMERA@};
                if (keep && (camera[0] != 0 || camera[1] != 0 || camera[2] != 0)) {
                    const pusu::Vec3 eye{camera[0], camera[1], camera[2]}, target{camera[3], camera[4], camera[5]};
                    const auto forward = pusu::normalized(target - eye);
                    const auto right = pusu::normalized(pusu::cross(forward, pusu::Vec3{0, 0, 1}));
                    const auto up = pusu::cross(right, forward);
                    view.camera.position = eye;
                    view.camera.frame0 = {right.x, right.y, right.z, 0, up.x, up.y, up.z, 0,
                                          -forward.x, -forward.y, -forward.z, 0, eye.x, eye.y, eye.z, 1};
                    view.camera.view = pusu::inverse_rigid(view.camera.frame0);
                }
                renderer.render(view, keep && @NOUI@ ? std::span<const pusu::InterfaceQuad>{} : interface.draw_data());
                if (!renderer.vulkan()->frame_ready()) throw std::runtime_error("Water play frame unavailable");
                if (keep) { screenshot(window, renderer.vulkan()); if (!strip) ++captures; }
                if (!renderer.present()) throw std::runtime_error("Water play present failed");
                interface.console_presented(scene.tick_milliseconds);
                renderer.after_present(scene, interface.draw_data());
                if (captures == 3) break;
                continue;
            }
        }
"""
NAMES = ("walking", "firing", "rings")


def build(build_dir, scratch, walk, look, turn, turns, start, no_ui, strip, camera):
    """The game's main with the script: same flags and libraries as pusu-game; its own objects are never touched."""
    main = Path(__file__).resolve().parents[1] / "src/game_main.cpp"
    source = main.read_text()
    hook = "if(test && test->harabe)test->harabe_input(interface,replay,buttons);"
    timer = "const double elapsed = "  # prefix: the right-hand side differs between versions
    for anchor in (ANCHOR, hook, timer):
        if source.count(anchor) != 1:
            raise RuntimeError(f"Review game_main.cpp before scripting water play: {anchor}")
    fill = lambda text: (text.replace("@WALK@", str(walk)).replace("@LOOK@", f"{float(look)}f")
                         .replace("@TURNS@", str(turns)).replace("@TURN@", f"{float(turn)}f")
                         .replace("@START@", str(start)).replace("@NOUI@", "true" if no_ui else "false")
                         .replace("@STRIP@", str(strip))
                         .replace("@CAMERA@", ", ".join(f"{float(v)}f" for v in camera)))
    source = (source.replace(hook, hook + fill(INPUT))
              .replace(timer, "const double elapsed = 1.0/30; [[maybe_unused]] const double wall_elapsed = ")
              .replace(ANCHOR, fill(PROBE) + ANCHOR))
    driver = scratch / "play.cpp"
    driver.write_text(STATE + source)
    commands = subprocess.check_output(["ninja", "-t", "commands", "pusu-game"], cwd=build_dir, text=True)
    rows = [shlex.split(line) for line in commands.splitlines()]
    compile_args, = [row for row in rows if "-c" in row and str(main) in row]
    obj = compile_args[compile_args.index("-o") + 1]
    subprocess.run(compile_args[:compile_args.index("-MD")] + ["-c", driver, "-o", scratch / "play.o"], cwd=build_dir, check=True)
    link, = [row for row in rows if obj in row and "bin/pusu-game" in row]
    binary = scratch / "bin/probe"
    binary.parent.mkdir()
    (scratch / "lib").symlink_to(build_dir / "lib", target_is_directory=True)
    link = [arg.replace(r"\$ORIGIN", "$ORIGIN") for arg in link[2:-2] if not arg.startswith("-Wl,--dependency-file=")]
    link[link.index(obj)] = scratch / "play.o"
    link[link.index("bin/pusu-game")] = binary
    subprocess.run(link, cwd=build_dir, check=True)
    return binary


def play(binary, data, run, chapter, args):
    run.mkdir(parents=True)
    settings = run / "settings.ini"
    lines = ["renderer=vulkan", f"width={args.width}", f"height={args.height}", "vsync=0", f"msaa={args.msaa}",
             f"ray_tracing={int(args.rays)}", f"ray_reflections={int(args.rays)}", f"hdr_tonemapping={args.hdr}",
             f"water_quality={args.quality}", f"render_scale={args.scale}"]
    if args.preset:
        lines.append(f"lighting_preset={args.preset}")
    settings.write_text("\n".join(lines) + "\n")
    env = dict(os.environ, TMPDIR=str(run), XDG_DATA_HOME=str(run), XDG_CONFIG_HOME=str(run),
               XDG_CACHE_HOME=str(run), SDL_AUDIODRIVER="dummy",
               VK_LOADER_DEBUG="layer", VK_INSTANCE_LAYERS="VK_LAYER_KHRONOS_validation", VK_LAYER_VALIDATE_SYNC="1")
    log = run / "game.log"
    with log.open("w") as stream:
        subprocess.run([binary, "--data", data, "--chapter", chapter, "--settings", settings],
                       env=env, stdout=stream, stderr=subprocess.STDOUT, check=True, timeout=600)
    text = log.read_text(errors="replace")
    if ('Inserted device layer "VK_LAYER_KHRONOS_validation"' not in text
            or any(error in text for error in ("Validation Error", "SYNC-HAZARD", "VUID-"))):
        raise RuntimeError(f"Missing or failed Vulkan validation in {log}")
    paths = sorted(run.glob("pusu-chapter-*/pusu/screenshots/pusu-*.png"))
    strips = len(range(0, args.walk - 3, args.strip)) if args.strip > 0 else 0
    if len(paths) != len(NAMES) + strips:
        raise RuntimeError(f"Expected {len(NAMES) + strips} captures in {run}, found {len(paths)}")
    for index, path in enumerate(paths[:strips]):
        Image.open(path).convert("RGB").save(run / f"strip-{index:02d}.png")
    paths = paths[strips:]
    images = {}
    for name, path in zip(NAMES, paths):
        images[name] = Image.open(path).convert("RGB")
        images[name].save(run / f"{name}.png")
    events = [line.split()[2:] for line in text.splitlines() if line.startswith("Water event ")]
    shots = [e for e in events if int(e[0]) >= args.walk + 25]
    waders = max((int(line.split()[line.split().index("waders") + 1]) for line in text.splitlines()
                  if line.startswith("Water play ") and " waders " in line), default=0)
    report = {"chapter": chapter, "events": len(events), "shot_events": len(shots), "waders": waders}
    if not waders:
        raise RuntimeError("No body stood in the water while walking")
    if not shots:
        raise RuntimeError("Firing at the water emitted no water events")
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("data", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--chapter", default="askeri_us_1")
    parser.add_argument("--walk", type=int, default=15, help="updates holding forward")
    parser.add_argument("--look", type=float, default=12.0, help="mouse units per update while looking down")
    parser.add_argument("--turn", type=float, default=0.0, help="mouse units per update while turning first")
    parser.add_argument("--turns", type=int, default=0, help="updates spent turning before the walk")
    parser.add_argument("--start", type=int, default=0, help="first chapter tick (ms) of the script")
    parser.add_argument("--no-ui", action="store_true", help="captures without the interface (opening fades)")
    parser.add_argument("--camera", type=float, nargs=6, default=[0.0] * 6, metavar=("X", "Y", "Z", "TX", "TY", "TZ"),
                        help="watch the captures from this fixed eye and target (world units)")
    parser.add_argument("--strip", type=int, default=0, help="also capture every N updates of the walk (strip-NN.png)")
    parser.add_argument("--rays", action="store_true")
    parser.add_argument("--preset", default="")
    parser.add_argument("--quality", type=int, default=1)
    parser.add_argument("--msaa", type=int, default=0)
    parser.add_argument("--hdr", type=int, default=1)
    parser.add_argument("--scale", type=int, default=100)
    parser.add_argument("--width", type=int, default=1280)
    parser.add_argument("--height", type=int, default=720)
    parser.add_argument("--probe", type=Path, help="directory holding bin/probe; built there when missing")
    parser.add_argument("--build-only", action="store_true")
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(mode=0o700, parents=True, exist_ok=True)
    scratch = args.probe.resolve() if args.probe else Path(tempfile.mkdtemp(dir=out, prefix="play-"))
    binary = scratch / "bin/probe"
    if not binary.exists():
        scratch.mkdir(mode=0o700, parents=True, exist_ok=True)
        binary = build(args.build.resolve(), scratch, args.walk, args.look, args.turn, args.turns, args.start, args.no_ui, args.strip, args.camera)
    if args.build_only:
        print(binary)
        raise SystemExit(0)
    report = play(binary, args.data.resolve(), out / args.chapter, args.chapter, args)
    (out / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))

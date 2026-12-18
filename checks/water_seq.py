"""Opt-in Vulkan water frame sequences: still water over time, and real walking through water.

still: a fixed view from water_view.py, nothing disturbs the water. The scene clock runs on at 30 Hz and a frame is
  kept every --every updates; the report gives the mean frame-to-frame change over the water (pixels where the
  enhanced surface differs from the original passes). --splash then drops one disturbance and keeps the same
  number of frames again, so the rings and their light can be compared with the undisturbed water.
walk: real gameplay. At the first controllable update the player is placed at --place (x y z, optional yaw in
  degrees), the script holds forward for --walk updates at 30 Hz and keeps a frame every --every updates from the
  game's own camera. PUSU_WATER_DEBUG=8 logs the wave field every frame (run, rest, reset, kicks, bodies).
Run inside a private display; see docs/WATER.md.
"""
import argparse
import json
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

from PIL import Image, ImageChops, ImageStat
from ray_ao import ANCHOR
from water_view import VIEWS

STATE = r"""
#include <cmath>
#include <sstream>
#include <string_view>
static int water_seq_frames = -1;
static int water_seq_walk = 0, water_seq_turns = 0;
static float water_seq_turn = 0;
static bool water_seq_slow = false;
"""
INPUT = r"""
            else if (water_seq_frames >= 0 && water_seq_frames < water_seq_turns) input.mouse_x += water_seq_turn;
            else if (water_seq_frames >= 0 && water_seq_frames < water_seq_turns + water_seq_walk) {
                const auto key = interface.binding("forward");
                if (key == SDL_SCANCODE_UNKNOWN) throw std::runtime_error("Unbound forward");
                replay.at(key) = 1;
                if (water_seq_slow) {
                    const auto walk = interface.binding("walk");
                    if (walk == SDL_SCANCODE_UNKNOWN) throw std::runtime_error("Unbound walk");
                    replay.at(walk) = 1;
                }
            }
"""
PROBE = r"""
        {
            // PUSU_WATER_SEQ: mode (0 still, 1 walk), eye xyz, target xyz, splash xyz, tick, frames, every, splash
            // frames; walk: place xyz (1e30 keeps the player where he is), turn updates, mouse units per turn update,
            // follow eye xyz and target xyz relative to the player (all 0: the game's own camera), 1 to walk slowly.
            static const auto seq = [] {
                std::array<float, 26> v{};
                std::istringstream in(std::getenv("PUSU_WATER_SEQ") ? std::getenv("PUSU_WATER_SEQ") : "");
                for (auto& value : v) if (!(in >> value)) throw std::runtime_error("PUSU_WATER_SEQ needs 26 numbers");
                return v;
            }();
            const int frames = int(seq[11]), every = int(seq[12]), splash_frames = int(seq[13]);
            if (seq[0] == 0 && scene.level && scene.tick_milliseconds >= std::uint32_t(seq[10])) {
                auto view = scene;
                auto config = settings;
                const pusu::Vec3 eye{seq[1], seq[2], seq[3]}, target{seq[4], seq[5], seq[6]}, splash{seq[7], seq[8], seq[9]};
                const auto forward = pusu::normalized(target - eye);
                const auto right = pusu::normalized(pusu::cross(forward, pusu::Vec3{0, 0, 1}));
                const auto up = pusu::cross(right, forward);
                view.camera.position = eye;
                view.camera.frame0 = {right.x, right.y, right.z, 0, up.x, up.y, up.z, 0,
                                      -forward.x, -forward.y, -forward.z, 0, eye.x, eye.y, eye.z, 1};
                view.camera.view = pusu::inverse_rigid(view.camera.frame0);
                view.particles = {};
                view.water_waders = {};
                view.water_events = {};
                std::cerr << "Water device " << renderer.hardware().renderer << '\n';
                auto draw = [&](int quality, bool keep) {
                    config.water_quality = quality;
                    renderer.apply_settings(config);
                    renderer.render(view, interface.draw_data());
                    if (!renderer.vulkan()->frame_ready()) throw std::runtime_error("Water frame unavailable");
                    if (keep) screenshot(window, renderer.vulkan());
                    if (!renderer.present()) throw std::runtime_error("Water present failed");
                };
                draw(0, false); draw(0, true);
                draw(1, false);
                for (int frame = 0; frame <= frames; ++frame) {
                    if (frame) view.time_seconds += 1.0 / 30;
                    draw(1, frame % every == 0);
                }
                if (splash_frames > 0) {
                    const pusu::WaterDisturbance events[]{{splash, {0, 0, -1}, 1.0f, 1}};
                    view.water_events = events;
                    for (int frame = 1; frame <= splash_frames; ++frame) {
                        view.time_seconds += 1.0 / 30;
                        draw(1, frame % every == 0);
                    }
                }
                break;
            }
            const auto* player = game.controlled_player();
            if (seq[0] == 1 && water_seq_frames < 0 && scene.level && player && scene.tick_milliseconds >= std::uint32_t(seq[10])) {
                auto* placed = const_cast<pusu::ActorState*>(player);
                if (seq[14] < 1.0e29f) {
                    placed->position = {seq[14], seq[15], seq[16]};
                    placed->previous_position = placed->position;
                }
                static SelfTest seq_test;
                test = &seq_test;
                water_seq_frames = 0;
                water_seq_walk = frames;
                water_seq_turns = int(seq[17]);
                water_seq_turn = seq[18];
                water_seq_slow = seq[25] != 0;
                std::cerr << "Water device " << renderer.hardware().renderer << '\n';
            }
            if (water_seq_frames >= 0) {
                const int f = water_seq_frames++;
                if (player)
                    std::cerr << "Water walk " << f << " t " << scene.time_seconds << " pos " << player->position.x << ' '
                              << player->position.y << ' ' << player->position.z << " angles " << player->angles.x << ' '
                              << player->angles.y << ' ' << player->angles.z << " waders " << scene.water_waders.size()
                              << " last_event " << (scene.water_events.empty() ? 0 : scene.water_events.back().serial) << '\n';
                else std::cerr << "Water walk " << f << " no control\n";
                auto view = scene;
                if (player && (seq[19] != 0 || seq[20] != 0 || seq[21] != 0)) {
                    const pusu::Vec3 eye{player->position.x + seq[19], player->position.y + seq[20], player->position.z + seq[21]},
                        target{player->position.x + seq[22], player->position.y + seq[23], player->position.z + seq[24]};
                    const auto forward = pusu::normalized(target - eye);
                    const auto right = pusu::normalized(pusu::cross(forward, pusu::Vec3{0, 0, 1}));
                    const auto up = pusu::cross(right, forward);
                    view.camera.position = eye;
                    view.camera.frame0 = {right.x, right.y, right.z, 0, up.x, up.y, up.z, 0,
                                          -forward.x, -forward.y, -forward.z, 0, eye.x, eye.y, eye.z, 1};
                    view.camera.view = pusu::inverse_rigid(view.camera.frame0);
                }
                renderer.render(view, interface.draw_data());
                if (!renderer.vulkan()->frame_ready()) throw std::runtime_error("Water walk frame unavailable");
                if (f >= water_seq_turns && (f - water_seq_turns) % every == 0) screenshot(window, renderer.vulkan());
                if (!renderer.present()) throw std::runtime_error("Water walk present failed");
                interface.console_presented(scene.tick_milliseconds);
                renderer.after_present(scene, interface.draw_data());
                if (f >= water_seq_turns + frames) break;
                continue;
            }
        }
"""


def build(build_dir, scratch):
    """The game's main with the probe: same flags and libraries as pusu-game; its own objects are never touched."""
    # The game_main.cpp the build was made from (a build of another checkout works too).
    home = next(line.split("=", 1)[1] for line in (build_dir / "CMakeCache.txt").read_text().splitlines()
                if line.startswith("CMAKE_HOME_DIRECTORY:"))
    main = Path(home) / "src/game_main.cpp"
    source = main.read_text()
    hook = "if(test && test->harabe)test->harabe_input(interface,replay,buttons);"
    timer = "const double elapsed = "  # prefix: the right-hand side differs between versions
    for anchor in (ANCHOR, hook, timer):
        if source.count(anchor) != 1:
            raise RuntimeError(f"Review game_main.cpp before scripting water sequences: {anchor}")
    source = (source.replace(hook, hook + INPUT)
              .replace(timer, "const double elapsed = 1.0/30; [[maybe_unused]] const double wall_elapsed = ")
              .replace(ANCHOR, PROBE + ANCHOR))
    driver = scratch / "seq.cpp"
    driver.write_text(STATE + source)
    commands = subprocess.check_output(["ninja", "-t", "commands", "pusu-game"], cwd=build_dir, text=True)
    rows = [shlex.split(line) for line in commands.splitlines()]
    compile_args, = [row for row in rows if "-c" in row and str(main) in row]
    obj = compile_args[compile_args.index("-o") + 1]
    subprocess.run(compile_args[:compile_args.index("-MD")] + ["-c", driver, "-o", scratch / "seq.o"], cwd=build_dir, check=True)
    link, = [row for row in rows if obj in row and "bin/pusu-game" in row]
    binary = scratch / "bin/probe"
    binary.parent.mkdir()
    (scratch / "lib").symlink_to(build_dir / "lib", target_is_directory=True)
    link = [arg.replace(r"\$ORIGIN", "$ORIGIN") for arg in link[2:-2] if not arg.startswith("-Wl,--dependency-file=")]
    link[link.index(obj)] = scratch / "seq.o"
    link[link.index("bin/pusu-game")] = binary
    subprocess.run(link, cwd=build_dir, check=True)
    return binary


def run(binary, data, out, chapter, values, args):
    out.mkdir(parents=True)
    settings = out / "settings.ini"
    settings.write_text("\n".join(["renderer=vulkan", f"width={args.width}", f"height={args.height}", "vsync=0", "msaa=0",
                                   f"ray_tracing={int(args.rays)}", f"ray_reflections={int(args.rays)}", "ray_shadows=0",
                                   "bloom=0", f"water_quality={args.quality}", f"hdr_tonemapping={args.hdr}"]) + "\n")
    env = dict(os.environ, TMPDIR=str(out), XDG_DATA_HOME=str(out), XDG_CONFIG_HOME=str(out), XDG_CACHE_HOME=str(out),
               SDL_AUDIODRIVER="dummy", PUSU_WATER_SEQ=" ".join(str(float(v)) for v in values))
    if args.debug:
        env["PUSU_WATER_DEBUG"] = str(args.debug)
    log = out / "game.log"
    with log.open("w") as stream:
        subprocess.run([binary, "--data", data, "--chapter", chapter, "--settings", settings],
                       env=env, stdout=stream, stderr=subprocess.STDOUT, check=True, timeout=900)
    paths = sorted(out.glob("pusu-chapter-*/pusu/screenshots/pusu-*.png"))
    images = []
    for index, path in enumerate(paths):
        image = Image.open(path).convert("RGB")
        image.save(out / f"seq-{index:03d}.png")
        images.append(image)
        path.unlink()
    return images, log.read_text(errors="replace")


def mean_change(a, b, mask):
    """Mean absolute change (0..255, all channels) over the mask's pixels, and the share of them changing > 8."""
    delta = ImageChops.difference(a, b).convert("L")
    stat = ImageStat.Stat(delta, mask)
    count = stat.count[0]
    moved = ImageStat.Stat(delta.point(lambda v: 255 if v > 8 else 0), mask).sum[0] / 255
    return {"mean": round(stat.mean[0], 3) if count else 0.0, "moved_share": round(moved / count, 4) if count else 0.0}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("data", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("mode", choices=("still", "walk"))
    parser.add_argument("--view", choices=sorted(VIEWS), default="canal")
    parser.add_argument("--chapter", default="surlar_3", help="walk: chapter to start")
    parser.add_argument("--tick", type=int, default=4000, help="walk: first chapter tick (ms) of the script")
    parser.add_argument("--place", type=float, nargs=3, default=[], help="walk: x y z")
    parser.add_argument("--turns", type=int, default=0, help="walk: updates spent turning before the walk")
    parser.add_argument("--turn", type=float, default=0.0, help="walk: mouse units per turning update")
    parser.add_argument("--frames", type=int, default=150, help="updates at 30 Hz (still: undisturbed; walk: holding forward)")
    parser.add_argument("--every", type=int, default=15, help="keep a frame every N updates")
    parser.add_argument("--splash", type=int, default=0, help="still: updates after one disturbance")
    parser.add_argument("--follow", type=float, nargs=6, default=[0.0] * 6, metavar=("EX", "EY", "EZ", "TX", "TY", "TZ"),
                        help="walk: watch from this eye and target, relative to the player (world units)")
    parser.add_argument("--hdr", type=int, default=1)
    parser.add_argument("--slow", action="store_true", help="walk: hold the walk key too")
    parser.add_argument("--rays", action="store_true")
    parser.add_argument("--quality", type=int, default=1)
    parser.add_argument("--debug", type=int, default=0, help="PUSU_WATER_DEBUG")
    parser.add_argument("--width", type=int, default=1280)
    parser.add_argument("--height", type=int, default=720)
    parser.add_argument("--probe", type=Path, help="directory holding bin/probe; built there when missing")
    parser.add_argument("--build-only", action="store_true")
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(mode=0o700, parents=True, exist_ok=True)
    scratch = args.probe.resolve() if args.probe else Path(tempfile.mkdtemp(dir=out, prefix="seq-"))
    binary = scratch / "bin/probe"
    if not binary.exists():
        scratch.mkdir(mode=0o700, parents=True, exist_ok=True)
        binary = build(args.build.resolve(), scratch)
    if args.build_only:
        print(binary)
        raise SystemExit(0)
    nan = 1.0e30  # "keep": the probe reads plain numbers
    place = (args.place or [nan] * 3) + [args.turns, args.turn] + args.follow + [int(args.slow)]
    if args.mode == "still":
        chapter, eye, target, splash, tick = VIEWS[args.view]
        values = [0, *eye, *target, *splash, tick, args.frames, args.every, args.splash, *place]
        images, _ = run(binary, args.data.resolve(), out / args.view, chapter, values, args)
        original, sequence = images[0], images[1:]
        quiet = len(range(0, args.frames + 1, args.every))
        # The water: where the enhanced surface differs from the original passes.
        mask = ImageChops.difference(original, sequence[0]).convert("L").point(lambda v: 255 if v > 6 else 0)
        report = {"view": args.view, "water_pixels": ImageStat.Stat(mask).sum[0] / 255,
                  "still": [mean_change(a, b, mask) for a, b in zip(sequence[:quiet - 1], sequence[1:quiet])]}
        report["still_mean"] = round(sum(s["mean"] for s in report["still"]) / max(len(report["still"]), 1), 3)
        if args.splash:
            ring = sequence[quiet:]
            report["disturbed"] = [mean_change(sequence[quiet - 1], r, mask) for r in ring]
        mask.save(out / args.view / "water-mask.png")
    else:
        values = [1, 0, 0, 0, 0, 0, 0, 0, 0, 0, args.tick, args.frames, args.every, 0, *place]
        images, text = run(binary, args.data.resolve(), out / args.chapter, args.chapter, values, args)
        walk = [line for line in text.splitlines() if line.startswith("Water walk ")]
        field = [line for line in text.splitlines() if line.startswith("Water field ")]
        report = {"chapter": args.chapter, "frames": len(images), "walk_lines": len(walk), "field_lines": len(field),
                  "first": walk[:1], "last": walk[-1:]}
    (out / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))

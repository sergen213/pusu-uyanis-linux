"""Opt-in Vulkan water check: fixed views of authored liquid surfaces, original passes against enhanced water.

For every view it captures the original passes, the enhanced surface, two frames of a ring made by an injected
disturbance and, with --bench, GPU frame times of both modes. Run inside a private display; see docs/WATER.md.
"""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile

from PIL import Image, ImageChops, ImageStat
from ray_ao import build_probe

# Chapter, camera, target, a point on the water for the injected disturbance (world units, Z up) and the game tick
# to wait for (some chapters open on a cut or a fade).
VIEWS = {
    "canal": ("surlar_3", (1000, 304, 130), (1700, 304, 44), (1400, 304, 44), 4000),
    "cave-pool": ("magara_1", (1290, 300, -630), (960, 200, -704), (1100, 237, -704), 40000),
    "cave-lake": ("magara_2", (-1128, -600, -430), (-1128, -1250, -500), (-1128, -900, -500), 4000),
    "cell": ("askeri_us_1", (-7300, 500, -1850), (-7300, 230, -1918), (-7300, 230, -1916), 4000),
    "green-pool": ("askeri_us_1", (-4340, -598, -2002), (-4655, -598, -2072), (-4550, -598, -2072), 4000),
    "cellar": ("surlar_4", (-3727, 2192, -898), (-4000, 1786, -968), (-3880, 1960, -968), 4000),
    "well": ("surlar_4", (-1790, 2000, -1110), (-1900, 2000, -1208), (-1872, 2000, -1208), 4000),
    "puddle": ("surlar_1", (82, -2196, -242), (-69, -2196, -312), (-69, -2196, -312), 4000),
    "harbour": ("haydarpasa_limani", (-1060, 3700, -950), (-2600, 5200, -1148), (-1600, 4300, -1148), 50000),
    "open-sea": ("haydarpasa_limani", (1500, 3700, -900), (1500, 7400, -1148), (1500, 4600, -1148), 50000),
}

PROBE = r"""
        static const auto water_view = [] {
            // PUSU_WATER_VIEW: eye xyz, target xyz, splash xyz, tick, bench (0/1).
            std::array<float, 11> v{};
            std::istringstream in(std::getenv("PUSU_WATER_VIEW") ? std::getenv("PUSU_WATER_VIEW") : "");
            for (auto& value : v) if (!(in >> value)) throw std::runtime_error("PUSU_WATER_VIEW needs 11 numbers");
            return v;
        }();
        if (scene.level && scene.tick_milliseconds >= std::uint32_t(water_view[9])) {
            auto view = scene;
            auto config = settings;
            const pusu::Vec3 eye{water_view[0], water_view[1], water_view[2]}, target{water_view[3], water_view[4], water_view[5]},
                splash{water_view[6], water_view[7], water_view[8]};
            const auto forward = pusu::normalized(target - eye);
            const auto right = pusu::normalized(pusu::cross(forward, pusu::Vec3{0, 0, 1}));
            const auto up = pusu::cross(right, forward);
            view.camera.position = eye;
            view.camera.frame0 = {right.x, right.y, right.z, 0, up.x, up.y, up.z, 0,
                                  -forward.x, -forward.y, -forward.z, 0, eye.x, eye.y, eye.z, 1};
            view.camera.view = pusu::inverse_rigid(view.camera.frame0);
            view.particles = {};
            view.water_waders = {};
            if (std::getenv("PUSU_WATER_FOG")) {
                // --fog: linear fog over the view (no water level enables fog in these views by itself).
                view.fog.enabled = true;
                view.fog.mode = 0x2601;
                view.fog.color = {0.35f, 0.38f, 0.42f, 1.0f};
                view.fog.start = 150.0f;
                view.fog.end = 2500.0f;
            }
            std::cerr << "Water device " << renderer.hardware().renderer << '\n'
                      << "Water tick " << scene.tick_milliseconds << '\n'
                      << "Water fog " << (view.fog.enabled ? 1 : 0) << '\n';
            auto draw = [&](int quality, bool keep) {
                config.water_quality = quality;
                renderer.apply_settings(config);
                renderer.render(view, interface.draw_data());
                if (!renderer.vulkan()->frame_ready()) throw std::runtime_error("Water frame unavailable");
                if (keep) screenshot(window, renderer.vulkan());
                if (!renderer.present()) throw std::runtime_error("Water present failed");
            };
            // Same clock and camera for both modes; each is drawn twice so a history-dependent pass has settled.
            draw(0, false); draw(0, true);
            draw(1, false); draw(1, true);
            // One disturbance, then the field runs on its own for two seconds of scene time.
            const pusu::WaterDisturbance events[]{{splash, {0, 0, -1}, 1.0f, 1}};
            view.water_events = events;
            for (int frame = 1; frame <= 60; ++frame) {
                view.time_seconds += 1.0 / 30;
                draw(1, frame == 15 || frame == 60);
            }
            view.water_events = {};
            if (water_view[10] != 0) {
                renderer.vulkan()->set_gpu_timing(true);
                for (int quality : {0, 1, 0, 1}) {
                    for (int frame = 0; frame < 4; ++frame) draw(quality, false);
                    (void)renderer.vulkan()->take_gpu_times();
                    // The scene clock runs as on a 240 Hz display.
                    for (int frame = 0; frame < 48; ++frame) { view.time_seconds += 1.0 / 240; draw(quality, false); }
                    const auto times = renderer.vulkan()->take_gpu_times();
                    double sum = 0;
                    for (double value : times) sum += value;
                    std::cerr << "Water gpu" << quality << ' ' << (times.empty() ? -1.0 : sum / double(times.size())) << '\n';
                }
            }
            break;
        }
"""


def replay(binary, data, run, chapter, args, view):
    run.mkdir(parents=True)
    settings = run / "settings.ini"
    lines = ["renderer=vulkan", f"width={args.width}", f"height={args.height}", "vsync=0", f"msaa={args.msaa}",
             f"ray_tracing={int(args.rays)}", f"ray_reflections={int(args.rays)}", "ray_shadows=0",
             f"hdr_tonemapping={int(args.hdr)}", "bloom=0", "water_quality=1"]
    if args.preset:
        # The preset's own ray tracing, samples and render scale, as the launcher applies it.
        lines = [line for line in lines if not line.startswith(("ray_tracing=", "ray_reflections=", "ray_shadows=", "msaa=", "hdr_tonemapping="))]
        lines.append(f"lighting_preset={args.preset}")
    if not args.preset or args.scale != 100:
        lines.append(f"render_scale={args.scale}")
    if args.fsr:
        lines += ["fsr_upscale=1", f"fsr_quality={args.fsr}"]
    if args.framegen:
        lines.append("fsr_frame_generation=1")
    settings.write_text("\n".join(lines) + "\n")
    env = dict(os.environ, TMPDIR=str(run), XDG_DATA_HOME=str(run), XDG_CONFIG_HOME=str(run),
               XDG_CACHE_HOME=str(run), SDL_AUDIODRIVER="dummy", PUSU_WATER_VIEW=view)
    if not args.bench:
        env.update(VK_LOADER_DEBUG="layer", VK_INSTANCE_LAYERS="VK_LAYER_KHRONOS_validation", VK_LAYER_VALIDATE_SYNC="1")
    if args.debug:
        env["PUSU_WATER_DEBUG"] = str(args.debug)
    if args.fog:
        env["PUSU_WATER_FOG"] = "1"
    log = run / "game.log"
    with log.open("w") as stream:
        subprocess.run([binary, "--data", data, "--chapter", chapter, "--settings", settings],
                       env=env, stdout=stream, stderr=subprocess.STDOUT, check=True, timeout=600)
    text = log.read_text(errors="replace")
    if not args.bench and ('Inserted device layer "VK_LAYER_KHRONOS_validation"' not in text
                           or any(error in text for error in ("Validation Error", "SYNC-HAZARD", "VUID-"))):
        raise RuntimeError(f"Missing or failed Vulkan validation in {log}")
    state = {}
    for line in text.splitlines():
        if line.startswith("Water "):
            key, value = line[6:].split(" ", 1)
            state[key] = value
    paths = sorted(run.glob("pusu-chapter-*/pusu/screenshots/pusu-*.png"))
    if len(paths) != 4:
        raise RuntimeError(f"Expected four captures in {run}, found {len(paths)}")
    names = ("original", "enhanced", "ring-early", "ring-late")
    images = {}
    for name, path in zip(names, paths):
        image = Image.open(path).convert("RGB")
        image.save(run / f"{name}.png")
        images[name] = image
    def changed(a, b):
        delta = ImageChops.difference(images[a], images[b])
        r, g, blue = delta.split()
        peak = ImageChops.lighter(r, ImageChops.lighter(g, blue))
        return {"pixels": sum(peak.histogram()[9:]), "mean": sum(ImageStat.Stat(delta).mean) / 3}
    report = {"chapter": chapter, "gpu": state.get("device"), "tick": int(state.get("tick", 0)), "fog": state.get("fog") == "1",
              "size": images["original"].size,
              "enhanced_vs_original": changed("original", "enhanced"), "ring_vs_still": changed("enhanced", "ring-early"),
              "ring_spread": changed("ring-early", "ring-late")}
    if not report["enhanced_vs_original"]["pixels"]:
        raise RuntimeError(f"Enhanced water changed nothing in {run}")
    if not report["ring_vs_still"]["pixels"]:
        raise RuntimeError(f"The disturbance left no ring in {run}")
    if args.bench:
        samples = {"gpu0": [], "gpu1": []}
        for line in text.splitlines():
            if line.startswith("Water gpu"):
                key, value = line[6:].split(" ", 1)
                samples[key].append(float(value))
        report["gpu_ms"] = {"original": samples["gpu0"], "enhanced": samples["gpu1"],
                            "added": min(samples["gpu1"]) - min(samples["gpu0"])}
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("data", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--view", action="append", choices=sorted(VIEWS))
    parser.add_argument("--rays", action="store_true")
    parser.add_argument("--preset", default="")
    parser.add_argument("--msaa", type=int, default=0)
    parser.add_argument("--hdr", type=int, default=1)
    parser.add_argument("--scale", type=int, default=100)
    parser.add_argument("--fsr", default="")
    parser.add_argument("--framegen", action="store_true")
    parser.add_argument("--fog", action="store_true", help="force linear fog over the view")
    parser.add_argument("--width", type=int, default=1280)
    parser.add_argument("--height", type=int, default=720)
    parser.add_argument("--bench", action="store_true")
    parser.add_argument("--debug", type=int, default=0)
    parser.add_argument("--probe", type=Path, help="directory holding bin/probe; built there when missing")
    parser.add_argument("--build-only", action="store_true", help="build the probe and print its path")
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(mode=0o700, parents=True, exist_ok=True)
    scratch = args.probe.resolve() if args.probe else Path(tempfile.mkdtemp(dir=out, prefix="probe-"))
    probe = scratch / "bin/probe"
    if not probe.exists():
        scratch.mkdir(mode=0o700, parents=True, exist_ok=True)
        probe = build_probe(args.build.resolve(), scratch, PROBE, fixed_step=True)
    if args.build_only:
        print(probe)
        raise SystemExit(0)
    results, failures = {}, {}
    for name in args.view or sorted(VIEWS):
        chapter, eye, target, splash, tick = VIEWS[name]
        values = [*eye, *target, *splash, tick, 1 if args.bench else 0]
        try:
            results[name] = replay(probe, args.data.resolve(), out / name, chapter, args,
                                   " ".join(str(float(v)) for v in values))
        except (RuntimeError, subprocess.SubprocessError) as error:
            failures[name] = str(error)
    report = json.dumps(results, indent=2)
    (out / "report.json").write_text(report + "\n")
    print(report)
    if failures:
        raise SystemExit("\n".join(f"{name}: {error}" for name, error in failures.items()))

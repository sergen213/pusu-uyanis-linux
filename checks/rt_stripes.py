"""Opt-in hunt for dark stripes that appear only with ray tracing. Requires a private display, Ninja build, retail data.

Walks from a chapter start, freezes the scene and renders it with the given settings ("rt"), with every ray
consumer off ("off") and with each ray effect off in turn. The detector then looks for thin, long runs of pixels
that are much darker with rays than without (acne, terminator lines, seams, cracks, skipped rows/columns) and
for rows or columns that are dark far more often than their neighbours (reconstruction or stride faults).

The source root is a separate argument so the same check can probe an unmodified older checkout read-only:
  python3 checks/rt_stripes.py --build BUILD --source ROOT --data DATA --out NEW_DIR --chapter 2 --preset launcher
"""
import argparse
import json
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

import numpy as np
from PIL import Image

ANCHOR = "renderer.render(scene, interface.draw_data());"

DRIVER = r"""
        {
            static SelfTest walk;
            static int updates{}, frame{};
            static const auto number = [](const char* name, int fallback) {
                const char* text = std::getenv(name);
                return text ? std::atoi(text) : fallback;
            };
            static const int walk_frames = number("PUSU_STRIPES_WALK", 30);
            static const int turn = number("PUSU_STRIPES_TURN", 0);
            static const int pitch = number("PUSU_STRIPES_PITCH", 0);
            static const int settle = number("PUSU_STRIPES_SETTLE", 12);
            static const int moving = number("PUSU_STRIPES_MOVING", 0);
            // PUSU_STRIPES_CUTSCENE=N: freeze on the Nth drawn frame of the opening cutscene instead.
            static const int cutscene = number("PUSU_STRIPES_CUTSCENE", 0);
            static int cinematic_frames{};
            if (++updates > 4000) throw std::runtime_error("No gameplay for the stripe capture");
            auto* vk = renderer.vulkan();
            const bool in_cutscene = cutscene && scene.level && !scene.gameplay_frame && ++cinematic_frames >= cutscene;
            if (cutscene && !in_cutscene) {
                if (scene.level && scene.gameplay_frame) throw std::runtime_error("The opening cutscene ended before the capture");
                continue;
            }
            if (in_cutscene) frame = walk_frames + 2;
            if (!test && !in_cutscene) {
                if (!game.controlled_player() || !scene.level || !scene.gameplay_frame || scene.tick_milliseconds < 3200) continue;
                test = &walk;
                walk.walking = walk_frames > 0;
                walk.moving = SelfTest::Clock::now();
                continue;
            }
            ++frame;
            static std::uint32_t settled_ms{};
            bool frozen = false, hide_objects = false;
            auto draw = [&](const auto& cfg, const std::string& name) {
                renderer.apply_settings(cfg);
                auto view = scene;
                if (frozen) view.tick_milliseconds += settled_ms += 33;
                if (hide_objects) view.objects = {};
                renderer.render(view, interface.draw_data());
                if (vk && !vk->frame_ready()) throw std::runtime_error("Missing capture frame");
                if (!name.empty()) {
                    auto path = screenshot(window, vk);
                    std::filesystem::rename(path, std::filesystem::temp_directory_path() / (name + ".png"));
                }
                if (!renderer.present()) throw std::runtime_error("Capture presentation failed");
            };
            if (frame <= walk_frames && (turn || pitch) && frame <= 20) {
                SDL_Event event{};
                event.type = SDL_MOUSEMOTION;
                event.motion.xrel = turn / 20;
                event.motion.yrel = pitch / 20;
                SelfTest::push(event);
            }
            if (frame == walk_frames + 1) walk.walking = false;
            if (frame <= walk_frames + 2) {
                const int last = frame - (walk_frames - moving);
                draw(settings, last >= 1 && last <= moving ? "move" + std::string(last < 10 ? "0" : "") + std::to_string(last) : "");
                interface.console_presented(scene.tick_milliseconds);
                renderer.after_present(scene, interface.draw_data());
                continue;
            }
            frozen = true;
            std::cerr << "Stripes level " << game.level_name() << "\nStripes tick " << scene.tick_milliseconds << '\n';
            auto capture = [&](const std::string& name, auto change) {
                auto cfg = settings;
                change(cfg);
                for (int k = 0; k < settle; ++k) draw(cfg, k + 1 == settle ? name : "");
            };
            capture("rt", [](auto&) {});
            capture("off", [](auto& c) {
                c.virtual_light_enabled = false;
                c.ray_area_lights = c.ray_reflections = c.ray_shadows = c.ray_contacts = false;
                c.ray_ao = c.ray_gi = c.ray_gi_second_bounce = false;
            });
            capture("shadows_off", [](auto& c) { c.ray_shadows = false; });
            capture("ao_off", [](auto& c) { c.ray_ao = false; });
            capture("gi_off", [](auto& c) { c.ray_gi = false; });
            capture("contacts_off", [](auto& c) { c.ray_contacts = false; });
            capture("reflections_off", [](auto& c) { c.ray_reflections = false; });
            capture("area_off", [](auto& c) { c.ray_area_lights = false; });
            capture("rt_again", [](auto&) {});
            // Walls and floors only: characters and props hidden, so their real shadows and
            // their relighting never count as bands. The reference is the raster image.
            hide_objects = true;
            capture("walls_rt", [](auto&) {});
            capture("walls_ref", [](auto& c) {
                c.rt_quality = 0;
                c.virtual_light_enabled = false;
                c.ray_area_lights = c.ray_reflections = c.ray_shadows = c.ray_contacts = false;
                c.ray_ao = c.ray_gi = c.ray_gi_second_bounce = false;
            });
            hide_objects = false;
            break;
        }
"""

PRESETS = {
    # The launcher's "3 Ray-Traced" button (src/launcher_main.cpp apply_preset) on a Vulkan RT device.
    "launcher": "renderer=vulkan\nmsaa=4\nanisotropy=16\nbloom=1\nhdr_tonemapping=1\nrender_scale=100\n"
                "temporal_upscale=0\nfsr_upscale=0\nfsr_frame_generation=0\ngamma=1\nexposure_ev=0\n"
                "virtual_light_enabled=0\nray_tracing=1\nray_shadows=1\nray_reflections=1\nray_ao=1\n"
                "ray_ao_filter=1\nray_contacts=1\nray_gi=1\nray_gi_second_bounce=0\nray_gi_filter=0\nray_area_lights=1\n",
    # "2 Enhanced" and "1 Original" with the OpenGL backend: the images players compare ray tracing against.
    "enhanced_gl": "renderer=opengl\nmsaa=4\nanisotropy=16\nbloom=1\nhdr_tonemapping=1\nrender_scale=100\n"
                   "temporal_upscale=0\nfsr_upscale=0\nfsr_frame_generation=0\ngamma=1\nexposure_ev=0\n"
                   "virtual_light_enabled=0\nray_tracing=0\n",
    "original_gl": "renderer=opengl\nmsaa=0\nanisotropy=1\nbloom=0\nhdr_tonemapping=0\nray_tracing=0\n",
}
VARIANTS = ["off", "shadows_off", "ao_off", "gi_off", "contacts_off", "reflections_off", "area_off"]


def build(build_dir, source_root, scratch):
    main = source_root / "src/game_main.cpp"
    source = main.read_text()
    if source.count(ANCHOR) != 1:
        raise RuntimeError("Review the game render loop before probing")
    timer = "const double elapsed = "  # prefix: the right-hand side differs between versions
    if source.count(timer) != 1:
        raise RuntimeError("Review the game clock before probing")
    source = (source.replace(timer, "const double elapsed = 1.0/30; [[maybe_unused]] const double wall_elapsed = ")
              .replace(ANCHOR, DRIVER + ANCHOR))
    driver = scratch / "probe.cpp"
    driver.write_text(source)
    commands = subprocess.check_output(["ninja", "-t", "commands", "pusu-game"], cwd=build_dir, text=True)
    rows = [shlex.split(line) for line in commands.splitlines()]
    compile_args, = [row for row in rows if "-c" in row and str(main) in row]
    obj = compile_args[compile_args.index("-o") + 1]
    probe_obj = scratch / "probe.o"
    # Reuse the real target's flags and libraries; never write its object, depfile or executable.
    subprocess.run(compile_args[:compile_args.index("-MD")] + ["-c", driver, "-o", probe_obj], cwd=build_dir, check=True)
    link, = [row for row in rows if obj in row and "bin/pusu-game" in row]
    binary = scratch / "bin/probe"
    binary.parent.mkdir()
    (scratch / "lib").symlink_to(build_dir / "lib", target_is_directory=True)
    link = [arg.replace(r"\$ORIGIN", "$ORIGIN") for arg in link[2:-2] if not arg.startswith("-Wl,--dependency-file=")]
    link[link.index(obj)] = probe_obj
    link[link.index("bin/pusu-game")] = binary
    # An older build may name a library from a since-deleted temporary prefix; take the
    # same file name from LD_LIBRARY_PATH instead.
    search = [Path(p) for p in os.environ.get("LD_LIBRARY_PATH", "").split(":") if p]
    for i, arg in enumerate(link):
        if isinstance(arg, str) and arg.startswith("/") and ".so" in arg and not Path(arg).exists():
            found = [d / Path(arg).name for d in search if (d / Path(arg).name).exists()]
            if found:
                link[i] = str(found[0])
    subprocess.run(link, cwd=build_dir, check=True)
    return binary


def luminance(path):
    rgb = np.asarray(Image.open(path).convert("RGB"), dtype=np.float32) / 255.0
    return rgb @ np.array([0.2126, 0.7152, 0.0722], dtype=np.float32)


def detect(rt, off, hud_rows=0):
    """Thin long dark runs in rt relative to off, and rows/columns dark far more often than neighbours."""
    a, b = luminance(rt), luminance(off)
    dark = (b - a > 0.12) & (a < 0.55 * b)
    if hud_rows:
        dark[:hud_rows] = False
    h, w = dark.shape
    findings = []
    # Long runs along rows, columns and both diagonals.
    def runs(mask, axis_name, min_len):
        out = []
        for index, line in enumerate(mask):
            padded = np.concatenate(([0], line.astype(np.int8), [0]))
            edges = np.flatnonzero(np.diff(padded))
            for start, stop in zip(edges[::2], edges[1::2]):
                if stop - start >= min_len:
                    out.append({"axis": axis_name, "index": int(index), "start": int(start), "length": int(stop - start)})
        return out
    min_len = max(24, w // 40)
    found = runs(dark, "row", min_len) + runs(dark.T, "column", min_len)
    # A wide dark area is a shadow or occlusion, not a stripe: keep runs whose neighbours across are not dark.
    for f in found:
        if f["axis"] == "row":
            y, x0, x1 = f["index"], f["start"], f["start"] + f["length"]
            across = [dark[max(0, y - 4), x0:x1].mean(), dark[min(h - 1, y + 4), x0:x1].mean()]
        else:
            x, y0, y1 = f["index"], f["start"], f["start"] + f["length"]
            across = [dark[y0:y1, max(0, x - 4)].mean(), dark[y0:y1, min(w - 1, x + 4)].mean()]
        if min(across) < 0.5:
            findings.append(f)
    rows, cols = dark.mean(axis=1), dark.mean(axis=0)
    def banded(profile):
        out = []
        for i in range(2, len(profile) - 2):
            neighbours = np.r_[profile[i - 2:i], profile[i + 1:i + 3]]
            if profile[i] > 0.05 and profile[i] > 4 * neighbours.mean() + 0.02:
                out.append(int(i))
        return out
    return {"dark_fraction": float(dark.mean()), "thin_runs": findings[:200], "thin_run_count": len(findings),
            "banded_rows": banded(rows)[:100], "banded_columns": banded(cols)[:100]}, dark


def blur(image, radius):
    """Box blur by cumulative sums, same size, edges clamped."""
    padded = np.pad(image, radius, mode="edge")
    c = padded.cumsum(0).cumsum(1)
    c = np.pad(c, ((1, 0), (1, 0)))
    k = 2 * radius + 1
    return (c[k:, k:] - c[:-k, k:] - c[k:, :-k] + c[:-k, :-k]) / (k * k)


def detect_bands(rt, ref, explained=None, hud_rows=0):
    """Elongated areas that ray tracing makes darker than the reference: bands along wall feet, corners and seams.
    Darkening that disappears when only character/prop shadows are off (explained) is a real shadow and is ignored."""
    from scipy import ndimage
    a, b = blur(luminance(rt), 2), blur(luminance(ref), 2)
    darker = b - a
    mask = (darker > 0.025) & (a < 0.85 * b) & (b > 0.04)
    if explained is not None:
        s = blur(luminance(explained), 2)
        mask &= ~(s - a > 0.5 * darker)
    if hud_rows:
        mask[:hud_rows] = False
        mask[-2 * hud_rows:, : mask.shape[1] // 5] = False  # weapon and ammo panel
        mask[-3 * hud_rows:, -mask.shape[1] // 12:] = False  # health figure
    labels, count = ndimage.label(mask, structure=np.ones((3, 3)))
    h, w = mask.shape
    bands = []
    for index, region in enumerate(ndimage.find_objects(labels), 1):
        ys, xs = np.nonzero(labels[region] == index)
        if len(ys) < 0.0004 * w * h:
            continue
        cov = np.cov(np.vstack([xs, ys]).astype(np.float64))
        values = np.sort(np.linalg.eigvalsh(cov))
        length, width = 4 * np.sqrt(max(values[1], 0)), 4 * np.sqrt(max(values[0], 1e-6))
        depth = float((darker[region][labels[region] == index] / np.maximum(b[region][labels[region] == index], 1e-3)).mean())
        if length >= w / 12 and length / width >= 4 and depth >= 0.12:
            bands.append({"x": int(region[1].start + xs.mean()), "y": int(region[0].start + ys.mean()),
                          "length": round(float(length), 1), "width": round(float(width), 1), "darkening": round(depth, 3)})
    return {"bands": bands, "band_count": len(bands)}, mask


def detect_hatch(rt, ref, hud_rows=0):
    """Regular stripe patterns in the ray-traced change: the strongest non-low frequency of the lighting ratio
    against the median spectrum. Informative only: real geometry such as corrugated sheet also scores."""
    # The lighting change as a ratio: brighter light over brick rows or tiles is not a pattern of its own.
    d = np.log((luminance(rt) + 0.02) / (luminance(ref) + 0.02))
    d = d[hud_rows: d.shape[0] - 3 * hud_rows] if hud_rows else d
    d = d - blur(d, 4)
    spectrum = np.abs(np.fft.rfft2(d * np.outer(np.hanning(d.shape[0]), np.hanning(d.shape[1]))))
    fy = np.abs(np.fft.fftfreq(d.shape[0]))[:, None]
    fx = np.fft.rfftfreq(d.shape[1])[None, :]
    radius = np.hypot(fx, fy)
    usable = radius > 0.05
    peak = float(spectrum[usable].max())
    ratio = peak / float(np.median(spectrum[usable]))
    at = np.unravel_index(np.argmax(np.where(usable, spectrum, 0)), spectrum.shape)
    return {"hatch_ratio": round(ratio, 1), "hatch_period_px": round(1 / float(radius[at]), 2)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--source", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--data", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True, help="New evidence directory")
    parser.add_argument("--chapter", type=int, default=2)
    parser.add_argument("--preset", default="launcher", help="launcher, or a lighting_preset name (performance..ultra)")
    parser.add_argument("--width", type=int, default=1920)
    parser.add_argument("--height", type=int, default=1080)
    parser.add_argument("--fsr", choices=["balanced", "performance", "ultra_performance", "quality"])
    parser.add_argument("--walk", type=int, default=30)
    parser.add_argument("--turn", type=int, default=0)
    parser.add_argument("--pitch", type=int, default=0)
    parser.add_argument("--moving", type=int, default=0, help="Also save the last N walking frames")
    parser.add_argument("--cutscene", type=int, default=0, help="Freeze on this frame of the opening cutscene")
    parser.add_argument("--set", action="append", default=[], metavar="KEY=VALUE")
    parser.add_argument("--max-runs", type=int, default=-1, help="Fail when more thin dark runs than this are found")
    parser.add_argument("--max-bands", type=int, default=-1, help="Fail when more wall/floor dark bands than this are found")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(mode=0o700, parents=True)
    text = PRESETS.get(args.preset) or f"lighting_preset={args.preset}\nvirtual_light_enabled=0\n"
    text += f"width={args.width}\nheight={args.height}\nvsync=0\ngamepad=0\nauto_exposure=0\n"
    if args.fsr:
        text += f"msaa=0\ntemporal_upscale=0\nfsr_upscale=1\nfsr_quality={args.fsr}\n"
    text += "".join(line + "\n" for line in args.set)
    # Later lines win; the game rejects duplicate keys.
    merged = {}
    for line in text.splitlines():
        key, value = line.split("=", 1)
        merged[key] = value
    text = "".join(f"{k}={v}\n" for k, v in merged.items())
    (out / "settings.ini").write_text(text)
    env = dict(os.environ, TMPDIR=str(out), XDG_DATA_HOME=str(out), XDG_CONFIG_HOME=str(out), XDG_CACHE_HOME=str(out),
               SDL_AUDIODRIVER="dummy", PUSU_STRIPES_WALK=str(args.walk), PUSU_STRIPES_TURN=str(args.turn),
               PUSU_STRIPES_PITCH=str(args.pitch), PUSU_STRIPES_MOVING=str(args.moving),
               PUSU_STRIPES_CUTSCENE=str(args.cutscene))
    for key in ("VK_LOADER_DEBUG", "VK_INSTANCE_LAYERS", "VK_LAYER_VALIDATE_SYNC", "PUSU_GPU_CSV"):
        env.pop(key, None)
    log = out / "game.log"
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        binary = build(args.build.resolve(), args.source.resolve(), Path(tmp))
        with log.open("w") as stream:
            subprocess.run([binary, "--data", args.data.resolve(), "--chapter", str(args.chapter), "--settings", out / "settings.ini"],
                           env=env, stdout=stream, stderr=subprocess.STDOUT, check=True, timeout=600)
    report = {"settings": text.splitlines(), "chapter": args.chapter}
    hud = args.height // 20
    result, mask = detect(out / "rt.png", out / "off.png", hud)
    report["rt_vs_off"] = result
    Image.fromarray((mask * 255).astype(np.uint8)).save(out / "dark_mask.png")
    report["repeat_changed"] = int((np.asarray(Image.open(out / "rt.png")) != np.asarray(Image.open(out / "rt_again.png"))).any(axis=2).sum())
    # Which effect owns the stripes: switching it off removes them.
    report["feature_off"] = {name: detect(out / "rt.png", out / f"{name}.png", hud)[0]["thin_run_count"] for name in VARIANTS[1:]}
    bands, band_mask = detect_bands(out / "walls_rt.png", out / "walls_ref.png", None, hud)
    Image.fromarray((band_mask * 255).astype(np.uint8)).save(out / "band_mask.png")
    report["walls"] = bands | detect_hatch(out / "walls_rt.png", out / "walls_ref.png", hud)
    (out / "report.json").write_text(json.dumps(report, indent=1) + "\n")
    print(json.dumps({k: v for k, v in report.items() if k != "settings"} | {"rt_vs_off": {k: v for k, v in result.items() if k != "thin_runs"}}, indent=1))
    walls = report["walls"]
    if args.max_bands >= 0 and walls["band_count"] > args.max_bands:
        raise SystemExit(f"{walls['band_count']} dark bands on walls/floors with ray tracing (limit {args.max_bands}); see {out}/band_mask.png")
    if args.max_runs >= 0 and result["thin_run_count"] > args.max_runs:
        raise SystemExit(f"{result['thin_run_count']} thin dark runs with ray tracing (limit {args.max_runs}); see {out}/dark_mask.png")


if __name__ == "__main__":
    main()

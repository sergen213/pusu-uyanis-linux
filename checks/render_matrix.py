"""Run isolated opening replays serially on an existing display with validation and Linux diagnostics."""
import argparse
from collections import Counter
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import time

from game_replay import verify


def verify_probe_centers(data, out):
    original = data / "textures/cubemaps/level/pl/surlar_1_info.txt"
    if not original.is_file() or hashlib.sha256(original.read_bytes()).hexdigest() != (
            "e8ea76357c55662b10ec2c5cbe6193e59365e1df0cdcd2db06821562c08d8d03"):
        print("Baba Evi cubemap comparison unavailable for this data revision")
        return

    def probes(path):
        records = list(struct.iter_unpack("<3fI", path.read_bytes()))
        if not records or records[-1][3] != 99999999:
            raise RuntimeError(f"Missing cubemap sentinel in {path}")
        rgb = memoryview(path.with_name("surlar_1").read_bytes())
        ends = [row[3] for row in records[1:-1]] + [len(rgb)]
        for row, end in zip(records[:-1], ends):
            if not row[3] < end <= len(rgb):
                raise RuntimeError(f"Invalid cubemap offsets in {path}")
            yield row[:3], rgb[row[3]:end]

    source = list(probes(original))
    expected = Counter(center for center, _ in source)
    # Opening scripts admit another phone material after initial scene preparation.
    # Compare one complete registry, preserving coincident probes and ignoring order.
    cache = out / "report.json.data/pusu/cache/textures/cubemaps/level/pl/surlar_1"
    candidates = []
    for path in cache.rglob(original.name):
        actual = list(probes(path))
        candidates.append(Counter(center for center, _ in actual))
        reused = 0
        for index, (center, payload) in enumerate(actual):
            # P uses the first matching position and offset zero on a miss.
            ref = next((rgb for pos, rgb in source if all(abs(a-b) < 0.1 for a, b in zip(pos, center))),
                       source[0][1])
            if len(ref) != len(payload):
                continue
            if payload != ref:
                raise RuntimeError(f"Imported cubemap RGB changed at probe {index} in {path}")
            reused += 1
        if not reused:
            raise RuntimeError(f"No original reflection data reused in {path}")
        print(f"{reused}/{len(actual)} cubemap records matched imported RGB", flush=True)
    if not candidates:
        raise RuntimeError(f"No generated Baba Evi cubemap registry in {cache}")
    missing = min(sum((expected - current).values()) for current in candidates)
    if missing:
        raise RuntimeError(f"{missing} original cubemap centers missing in {cache}")


def sample(pid):
    # Chicken Run's lighting_perf procedure. A missing counter is unknown, never a measured zero.
    row = {"time": time.time()}
    try:
        for line in Path("/proc/pressure/io").read_text().splitlines():
            kind, *fields = line.split()
            if kind == "full":
                row["io_full_avg10_pct"] = float(dict(f.split("=") for f in fields)["avg10"])
    except OSError:
        pass
    clients = {}
    for fd in Path(f"/proc/{pid}/fdinfo").glob("*"):
        try:
            fields = dict(line.split(":", 1) for line in fd.read_text().splitlines() if ":" in line)
        except OSError:
            continue
        if "drm-client-id" in fields and "drm-memory-vram" in fields:
            value, unit = fields["drm-memory-vram"].split()
            if unit == "KiB":
                key = (fields.get("drm-pdev"), fields["drm-client-id"])
                clients[key] = int(value)
    if clients:
        row["vram_kib"] = sum(clients.values())
    return row


FSR_RATIOS = {"native": 1, "quality": 1.5, "balanced": 1.7, "performance": 2, "ultra_performance": 3}


def replay(game, data, out, mode, width, height, scale=100, temporal=False, fsr=False, generation=False, quality="custom"):
    out.mkdir(mode=0o700)
    renderer = "opengl" if mode == "opengl" else "vulkan"
    if renderer == "opengl":
        scale = 100
        temporal = fsr = generation = False
    diffuse_filter = mode == "rt-gi-filter"
    second = diffuse_filter or mode == "rt-second-bounce"
    full = second or mode == "rt-filtered"
    lighting = full or mode == "rt-lighting"
    rt = mode == "rt" or lighting
    settings = out / "settings.ini"
    settings.write_text(f"renderer={renderer}\nwidth={width}\nheight={height}\nrender_scale={scale}\nvsync=0\nmsaa=0\n"
                        f"fsr_upscale={int(fsr)}\nfsr_frame_generation={int(generation)}\n"
                        f"fsr_quality={quality}\n"
                        f"temporal_upscale={int(temporal)}\n"
                        f"ray_tracing={int(rt)}\nray_ao={int(rt)}\n"
                        f"ray_gi={int(lighting)}\nray_contacts={int(lighting)}\n"
                        f"ray_gi_second_bounce={int(second)}\n"
                        f"ray_gi_filter={int(diffuse_filter)}\n"
                        f"ray_area_lights={int(full)}\nray_ao_filter={int(full)}\n")
    env = dict(os.environ, HOME=str(out), XDG_CONFIG_HOME=str(out), XDG_DATA_HOME=str(out),
               XDG_CACHE_HOME=str(out), SDL_AUDIODRIVER="dummy")
    if renderer == "vulkan":
        env.update(VK_INSTANCE_LAYERS="VK_LAYER_KHRONOS_validation",
                   VK_LAYER_VALIDATE_SYNC="1", VK_LOADER_DEBUG="layer")
    report = out / "report.json"
    command = [game, "--data", data, "--settings", settings, "--self-test", report]
    with (out / "game.log").open("w") as log, (out / "linux.jsonl").open("w") as samples:
        with subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT, env=env) as child:
            deadline = time.monotonic() + 360
            try:
                while child.poll() is None:
                    print(json.dumps(sample(child.pid)), file=samples, flush=True)
                    if time.monotonic() >= deadline:
                        raise TimeoutError(f"Replay timed out in {out}")
                    try:
                        child.wait(timeout=2)
                    except subprocess.TimeoutExpired:
                        pass
            finally:
                if child.poll() is None:
                    child.terminate()
                    try:
                        child.wait(timeout=10)
                    except subprocess.TimeoutExpired:
                        child.kill()
                        child.wait()
                (out / "exit").write_text(f"{child.returncode}\n")
            if child.returncode:
                raise subprocess.CalledProcessError(child.returncode, command)
    result = json.loads(report.read_bytes())
    if (result["width"], result["height"]) != (width, height) or result["ray_ao"] is not rt:
        raise RuntimeError(f"Unexpected extent or AO selection in {report}")
    expected = tuple(max(1, (value * scale + 50) // 100) for value in (width, height))
    if fsr and quality != "custom":
        expected = tuple(max(1, int(value / FSR_RATIOS[quality])) for value in (width, height))
    if (result["internal_width"], result["internal_height"]) != expected:
        raise RuntimeError(f"Expected {expected} scene resolution in {report}")
    resets = sum(result[key] for key in ("fsr_starts", "fsr_discontinuities", "fsr_timeouts", "fsr_color_resets"))
    if bool(result["fsr_starts"]) != fsr or resets + result["generated_presentations"] > result["fsr_dispatches"]:
        raise RuntimeError(f"Inconsistent FSR history or generation counts in {report}")
    if (result["fsr_upscale"] is not fsr or result["fsr_frame_generation"] is not generation
            or bool(result["fsr_dispatches"]) != fsr or bool(result["generated_presentations"]) != generation
            or result["generated_presentations"] > result["fsr_dispatches"]
            or (renderer == "vulkan" and not result["vulkan_native_presentations"])):
        raise RuntimeError(f"Unexpected FSR dispatch or presentation counts in {report}")
    if result["temporal_upscale"] is not temporal:
        raise RuntimeError(f"Unexpected temporal upscaling selection in {report}")
    if result["ray_gi"] is not lighting or result["ray_contacts"] is not lighting:
        raise RuntimeError(f"Unexpected lighting selection in {report}")
    if result["ray_gi_second_bounce"] is not second:
        raise RuntimeError(f"Unexpected second bounce selection in {report}")
    if result["ray_gi_filter"] is not diffuse_filter:
        raise RuntimeError(f"Unexpected diffuse filter selection in {report}")
    if result["ray_ao_filter"] is not full or result["ray_area_lights"] is not full:
        raise RuntimeError(f"Unexpected AO filtering or area lights in {report}")
    verify(out, renderer, rt, require_audio=True, require_ao=rt, require_gi=lighting, require_contacts=lighting,
           require_restore=True, require_collision=True)
    verify_probe_centers(data, out)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game", type=Path)
    parser.add_argument("data", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--size", type=int, nargs=2, default=(1024, 768))
    parser.add_argument("--render-scale", type=int, default=100, choices=range(50,101),
                        metavar="50..100", help="Vulkan internal resolution in percent")
    parser.add_argument("--fsr", action="store_true")
    parser.add_argument("--fsr-quality", choices=(*FSR_RATIOS, "custom"), default="custom")
    parser.add_argument("--frame-generation", action="store_true")
    parser.add_argument("--temporal-upscale", action="store_true",
                        help="Enable temporal reconstruction for reduced-resolution Vulkan modes")
    parser.add_argument("--modes", nargs="+", choices=("opengl", "vulkan", "rt", "rt-lighting", "rt-filtered",
                                                      "rt-second-bounce", "rt-gi-filter"),
                        default=("opengl", "vulkan", "rt"))
    args = parser.parse_args()
    if args.fsr_quality != "custom" and not args.fsr:
        parser.error("--fsr-quality requires --fsr")
    if args.frame_generation and not args.fsr:
        parser.error("--frame-generation requires --fsr")
    if args.fsr and (args.temporal_upscale or all(mode == "opengl" for mode in args.modes)):
        parser.error("--fsr requires a Vulkan mode and incompatible temporal upscaling disabled")
    if args.temporal_upscale and (args.render_scale == 100 or all(mode == "opengl" for mode in args.modes)):
        parser.error("--temporal-upscale requires a Vulkan mode and --render-scale below 100")
    root = args.out.resolve()
    root.mkdir(mode=0o700, parents=True)
    game = args.game.resolve(strict=True)
    digest = hashlib.sha256(game.read_bytes()).hexdigest()
    (root / "game.sha256").write_text(f"{digest}  {game}\n")
    for mode in args.modes:
        print(mode, flush=True)
        replay(game, args.data.resolve(strict=True), root / mode, mode, *args.size, args.render_scale, args.temporal_upscale, args.fsr, args.frame_generation, args.fsr_quality)
        if hashlib.sha256(game.read_bytes()).hexdigest() != digest:
            raise RuntimeError("Game changed during measurement")

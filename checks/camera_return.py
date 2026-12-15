"""Repeat a live walk or frozen Harabe camera sweep on OpenGL, Vulkan and ray queries."""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import subprocess
import tempfile

from PIL import Image

import game_replay
from ray_ao import build_probe


PROBE = r"""
        static int count{};
        if(scene.level && scene.gameplay_frame && ++count==120) {
            if(bool(renderer.vulkan())!=(settings.renderer=="vulkan") ||
               (settings.ray_tracing && !renderer.hardware().hardware_ray_tracing))
                throw std::runtime_error("Camera probe backend unavailable");
            std::cerr<<"Camera "<<scene.tick_milliseconds<<" "<<renderer.hardware().renderer<<" rays="<<settings.ray_tracing<<'\n';
            // Translate the camera along its local X axis without advancing simulation.
            // Eleven presents shift each repeat across both frame slots and three-image cycles.
            for(int n=0;n<3;n++) for(float shift:{0.f,2.f,4.f,8.f,12.f,12.f,8.f,4.f,2.f,0.f,0.f}){
                auto view=scene;
                auto& c=view.camera;
                c.position.x+=shift*c.view[0];
                c.position.y+=shift*c.view[4];
                c.position.z+=shift*c.view[8];
                for(int i=0;i<3;++i)c.frame0[12+i]+=shift*c.view[i*4];
                c.view[12]-=shift;
                renderer.render(view,{});
                const auto image=screenshot(window,renderer.vulkan());
                std::cerr<<"View "<<int(shift)<<" "<<image.filename().string()<<'\n';
                if(!renderer.present())throw std::runtime_error("Missing camera presentation");
            }
            break;
        }
"""


WALK = r"""
        if(harabe && test->sample>=34 && test->sample<=55) {
            const auto& p=scene.camera.position;
            std::cerr<<"Walk "<<test->sample<<" "<<scene.tick_milliseconds<<" "
                     <<std::hexfloat<<p.x<<" "<<p.y<<" "<<p.z<<std::defaultfloat<<'\n';
            capture_screen=true;
        }
"""


def rgb_digest(path):
    with Image.open(path) as image:
        if image.size != (1024, 768):
            raise RuntimeError(f"Unexpected drawable size in {path}")
        return hashlib.sha256(image.convert("RGB").tobytes()).hexdigest()


def wall_edge_dips(ticks, images):
    # At these two seams the interior face can flash through for one frame.
    dips = {}
    for tick, x, y in ((3533, 472, 339), (3600, 600, 265)):
        i = ticks.index(tick)
        rows = []
        for path in images[i-1:i+2]:
            with Image.open(path) as image:
                rows.append(image.crop((x-60, y, x+61, y+1)).convert("L").tobytes())
        longest = streak = 0
        for a, b, c in zip(*rows):
            streak = streak + 1 if min(a, c) - b > 70 else 0
            longest = max(longest, streak)
        dips[tick] = longest
    return dips


def verify_walk(run, mode):
    game_replay.verify(run, "opengl" if mode == "opengl" else "vulkan", mode == "rt", harabe=True)
    lines = (run / "game.log").read_text(errors="replace").splitlines()
    events = [line for line in lines if line.startswith(("Walk ", "Screenshot: "))]
    if [line.split()[0] for line in events] != ["Walk", "Screenshot:"] * 22 + ["Screenshot:"]:
        raise RuntimeError(f"Missing or out-of-order walk captures in {run}")
    samples = [line.split() for line in events[:-1:2]]
    images = [Path(line.split('"')[1]).resolve() for line in events[1::2] + events[-1:]]
    final, = json.loads((run / "report.json").read_bytes())["evidence"]
    folder = run.resolve() / "report.json.data/pusu/screenshots"
    if (len(set(images)) != 23 or images[-1] != Path(final)
            or any(path.parent != folder for path in images)):
        raise RuntimeError(f"Unexpected walk evidence paths in {run}")
    ticks = [int(row[2]) for row in samples]
    positions = [row[3:] for row in samples]
    # The chapter grants control at 2 s. Sample numbers are logged after the update.
    if ([int(row[1]) for row in samples] != list(range(34, 56))
            or ticks != [2000 + n * 1000 // 30 for n in range(34, 56)]
            or any(len(p) != 3 or not all(math.isfinite(float.fromhex(v)) for v in p) for p in positions)
            or len({tuple(p) for p in positions}) < 2):
        raise RuntimeError(f"Invalid Harabe camera path or clock in {run}")
    views = {tick: rgb_digest(path) for tick, path in zip(ticks, images[:-1], strict=True)}
    final_digest = rgb_digest(images[-1])
    if len(set(views.values()) | {final_digest}) != len(images):
        raise RuntimeError(f"Repeated walk frame in {run}")
    return {"ticks": ticks, "positions": positions, "rgb_sha256": views, "final_rgb_sha256": final_digest,
            "wall_edge_longest_run": wall_edge_dips(ticks, images)}


def verify_wall_edges(results):
    flashes = [f"{mode} at {tick} ms ({count} adjacent pixels)" for mode, run in results.items()
               for tick, count in run["wall_edge_longest_run"].items() if count >= 4]
    if flashes:
        raise RuntimeError("Harabe wall seam flashed in " + ", ".join(flashes))


def verify(run, mode):
    log = (run / "game.log").read_text(errors="replace")
    if mode != "opengl" and ('Inserted device layer "VK_LAYER_KHRONOS_validation"' not in log
                            or any(x in log for x in ("Validation Error", "SYNC-HAZARD", "VUID-"))):
        raise RuntimeError(f"Vulkan validation missing or failed in {run}")
    camera, = [line for line in log.splitlines() if line.startswith("Camera ")]
    if not camera.endswith(f" rays={int(mode == 'rt')}"):
        raise RuntimeError(f"Unexpected backend in {run}: {camera}")
    samples = [line.split() for line in log.splitlines() if line.startswith("View ")]
    if [int(row[1]) for row in samples] != [0, 2, 4, 8, 12, 12, 8, 4, 2, 0, 0] * 3:
        raise RuntimeError(f"Incomplete camera sweep in {run}")
    if len({row[2] for row in samples}) != len(samples):
        raise RuntimeError(f"Reused screenshot path in {run}")
    views = {}
    for _, shift, filename in samples:
        path, = run.glob(f"pusu-chapter-*/pusu/screenshots/{filename}")
        digest = rgb_digest(path)
        if views.setdefault(shift, digest) != digest:
            raise RuntimeError(f"Changed pixels at camera offset {shift} in {path}")
    if len(set(views.values())) != len(views):
        raise RuntimeError(f"Distinct camera positions produced identical images in {run}")
    return {"camera": camera, "samples": len(samples), "rgb_sha256": views}


def replay(binary, data, run, mode, walk=False):
    run.mkdir()
    settings = run / "settings.ini"
    settings.write_text(f"renderer={'opengl' if mode == 'opengl' else 'vulkan'}\n"
                        "width=1024\nheight=768\nvsync=0\nmsaa=0\nbloom=0\nhdr_tonemapping=0\n"
                        f"ray_tracing={int(mode == 'rt')}\nray_shadows=1\nray_reflections=1\n")
    env = dict(os.environ, TMPDIR=str(run), XDG_DATA_HOME=str(run), XDG_CONFIG_HOME=str(run),
               XDG_CACHE_HOME=str(run), SDL_AUDIODRIVER="dummy")
    if mode != "opengl":
        env.update(VK_LOADER_DEBUG="layer", VK_INSTANCE_LAYERS="VK_LAYER_KHRONOS_validation",
                   VK_LAYER_VALIDATE_SYNC="1")
    extra = ["--self-test", run / "report.json"] if walk else []
    with (run / "game.log").open("w") as log:
        subprocess.run([binary, "--data", data, "--chapter", "2", "--settings", settings, *extra],
                       env=env, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=180)
    return verify_walk(run, mode) if walk else verify(run, mode)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("data", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--no-rt", action="store_true", help="Only compare OpenGL and Vulkan raster")
    parser.add_argument("--walk", action="store_true", help="Repeat live Harabe movement in fresh processes")
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(mode=0o700, parents=True)
    modes = ("opengl", "vulkan") if args.no_rt else ("opengl", "vulkan", "rt")
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        binary = build_probe(args.build.resolve(), Path(tmp), WALK if args.walk else PROBE, fixed_step=not args.walk)
        results = {m: replay(binary, args.data.resolve(), out / m, m, args.walk) for m in modes}
        if args.walk:
            for m in modes:
                repeat = replay(binary, args.data.resolve(), out / (m+"-repeat"), m, True)
                if repeat != results[m]:
                    raise RuntimeError(f"Walk changed across processes in {m}")
    if args.walk:
        if any((r["ticks"], r["positions"]) != (results["opengl"]["ticks"], results["opengl"]["positions"])
               for r in results.values()):
            raise RuntimeError("Live camera path differs across renderers")
    elif len({r["camera"].split()[1] for r in results.values()}) != 1:
        raise RuntimeError("Scene ticks differ across renderers")
    if "rt" in results and results["rt"]["rgb_sha256"] == results["vulkan"]["rgb_sha256"]:
        raise RuntimeError("Ray queries made no visible difference")
    (out / "summary.json").write_text(json.dumps(results, indent=2) + "\n")
    if args.walk:
        verify_wall_edges(results)


if __name__ == "__main__":
    main()

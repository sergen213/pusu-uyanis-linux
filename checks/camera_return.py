"""Repeat a frozen Harabe camera sweep on OpenGL, Vulkan and ray queries."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile

from PIL import Image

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
        with Image.open(path) as image:
            if image.size != (1024, 768):
                raise RuntimeError(f"Unexpected drawable size in {path}")
            digest = hashlib.sha256(image.convert("RGB").tobytes()).hexdigest()
        if views.setdefault(shift, digest) != digest:
            raise RuntimeError(f"Changed pixels at camera offset {shift} in {path}")
    if len(set(views.values())) != len(views):
        raise RuntimeError(f"Distinct camera positions produced identical images in {run}")
    return {"camera": camera, "samples": len(samples), "rgb_sha256": views}


def replay(binary, data, run, mode):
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
    with (run / "game.log").open("w") as log:
        subprocess.run([binary, "--data", data, "--chapter", "2", "--settings", settings],
                       env=env, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=180)
    return verify(run, mode)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("data", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--no-rt", action="store_true", help="Only compare OpenGL and Vulkan raster")
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(mode=0o700, parents=True)
    modes = ("opengl", "vulkan") if args.no_rt else ("opengl", "vulkan", "rt")
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        binary = build_probe(args.build.resolve(), Path(tmp), PROBE, fixed_step=True)
        results = {m: replay(binary, args.data.resolve(), out / m, m) for m in modes}
    if len({r["camera"].split()[1] for r in results.values()}) != 1:
        raise RuntimeError("Scene ticks differ across renderers")
    if "rt" in results and results["rt"]["rgb_sha256"] == results["vulkan"]["rgb_sha256"]:
        raise RuntimeError("Ray queries made no visible difference")
    (out / "summary.json").write_text(json.dumps(results, indent=2) + "\n")


if __name__ == "__main__":
    main()

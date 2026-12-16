"""Opt-in Vulkan area light check using an isolated view of the five Sanayi Sitesi windows."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile

from PIL import Image, ImageChops
from ray_ao import build_probe

PROBE = r"""
        if (scene.level && scene.tick_milliseconds >= 4000) {
            auto view = scene;
            auto config = settings;
            if (!config.ray_area_lights || config.virtual_light_enabled || config.ray_ao ||
                config.ray_contacts || config.ray_gi || config.ray_shadows || config.ray_reflections)
                throw std::runtime_error("Unexpected area light test settings");
            std::cerr << "Area device " << renderer.hardware().renderer << '\n'
                      << "Area tick " << scene.tick_milliseconds << '\n'
                      << "Area rays " << int(config.ray_tracing) << '\n';
            // PL window centers span x=4300..5228, y=-1720, z=-632. Look toward -Y.
            view.camera.position = {4764, -1536, -650};
            view.camera.frame0 = {-1,0,0,0, 0,0,1,0, 0,1,0,0, 4764,-1536,-650,1};
            view.camera.view = pusu::inverse_rigid(view.camera.frame0);
            for (bool enabled : {false, true, true, false}) {
                config.ray_area_lights = enabled;
                renderer.apply_settings(config);
                renderer.render(view, interface.draw_data());
                if (!renderer.vulkan()->frame_ready()) throw std::runtime_error("Area frame unavailable");
                screenshot(window, renderer.vulkan());
                if (!renderer.present()) throw std::runtime_error("Area present failed");
            }
            break;
        }
"""


def replay(binary, data, run, rays, physical):
    run.mkdir()
    settings = run / "settings.ini"
    settings.write_text("renderer=vulkan\nwidth=1024\nheight=768\nvsync=0\nmsaa=0\n"
                        f"ray_tracing={int(rays)}\nray_area_lights=1\nhdr_tonemapping=1\n"
                        f"rt_quality={3 if physical else 0}\n"
                        "virtual_light_enabled=0\nray_shadows=0\nray_reflections=0\n")
    env = dict(os.environ, TMPDIR=str(run), XDG_DATA_HOME=str(run), XDG_CONFIG_HOME=str(run),
               XDG_CACHE_HOME=str(run), SDL_AUDIODRIVER="dummy", VK_LOADER_DEBUG="layer",
               VK_INSTANCE_LAYERS="VK_LAYER_KHRONOS_validation", VK_LAYER_VALIDATE_SYNC="1")
    log = run / "game.log"
    with log.open("w") as stream:
        subprocess.run([binary, "--data", data, "--chapter", "laboratuar", "--settings", settings],
                       env=env, stdout=stream, stderr=subprocess.STDOUT, check=True, timeout=300)
    text = log.read_text(errors="replace")
    if ('Inserted device layer "VK_LAYER_KHRONOS_validation"' not in text
            or any(error in text for error in ("Validation Error", "SYNC-HAZARD", "VUID-"))):
        raise RuntimeError(f"Missing or failed Vulkan validation in {log}")
    state = dict(line[5:].split(" ", 1) for line in text.splitlines() if line.startswith("Area "))
    if int(state["rays"]) != int(rays):
        raise RuntimeError(f"Unexpected ray setting in {log}")
    paths = sorted(run.glob("pusu-chapter-*/pusu/screenshots/pusu-*.png"))
    a, b, c, d = [Image.open(path).convert("RGB") for path in paths]
    if any(image.size != (1024, 768) for image in (a, b, c, d)):
        raise RuntimeError(f"Unexpected capture size in {run}")
    if ImageChops.difference(a, d).getbbox() or ImageChops.difference(b, c).getbbox():
        raise RuntimeError(f"Unstable captures in {run}")
    delta = ImageChops.difference(a, b)
    if bool(delta.getbbox()) != rays or ImageChops.subtract(a, b).getbbox():
        raise RuntimeError(f"Unexpected area light response in {run}")
    r, g, blue = delta.split()
    return {"rays": rays, "gpu": state["device"], "tick": int(state["tick"]), "size": a.size,
            "changed_pixels": sum(ImageChops.lighter(r, ImageChops.lighter(g, blue)).histogram()[1:]),
            "max_delta": max(hi for lo, hi in delta.getextrema()), "frames": [str(path) for path in paths]}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("data", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--physical", action="store_true")
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(mode=0o700, parents=True)
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        probe = build_probe(args.build.resolve(), Path(tmp), PROBE, fixed_step=True)
        results = [replay(probe, args.data.resolve(), out / name, rays, args.physical)
                   for name, rays in (("ray-query", True), ("raster", False))]
    report = json.dumps(results, indent=2)
    (out / "report.json").write_text(report + "\n")
    print(report)

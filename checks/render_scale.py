"""Validate Vulkan internal resolution, restored output and full-size UI against retail data."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile

from PIL import Image, ImageChops

from ray_ao import build_probe


PROBE = r"""
        static unsigned frames{};
        // Harabe is still faded to black at frame 30. Use the lighting replay's visible frame.
        if (scene.level && ++frames == 120) {
            auto config = settings;
            std::array<pusu::InterfaceQuad,1> bar;
            bar[0].rect = {102, 721, 819, 9};
            bar[0].shader = "progress_bar";
            bar[0].full_viewport = true;
            materials.construct(bar[0].shader, 0, 0, false);
            for (bool loading : {false, true}) for (bool hdr : {false, true}) {
                config.hdr_tonemapping = hdr;
                for (int scale : {100, 67, 50, 100}) {
                    config.render_scale = scale;
                    renderer.apply_settings(config);
                    if (loading) renderer.render_loading(bar);
                    else renderer.render(scene, interface.draw_data());
                    if (!renderer.vulkan()->frame_ready()) throw std::runtime_error("Scale frame unavailable");
                    int w{}, h{};
                    renderer.vulkan()->scene_size(w, h);
                    if (w != (drawable_width*scale+50)/100 || h != (drawable_height*scale+50)/100)
                        throw std::runtime_error("Unexpected Vulkan target size");
                    std::cerr << "Scale " << loading << ' ' << hdr << ' ' << scale << ' ' << w << ' ' << h << '\n';
                    screenshot(window, renderer.vulkan());
                    if (!renderer.present()) throw std::runtime_error("Scale present failed");
                }
            }
            if(std::getenv("PUSU_CHECK_TEMPORAL"))for(bool hdr:{false,true}) {
                config.hdr_tonemapping=hdr;
                config.bloom=false;
                config.gamma=1;
                config.ray_ao=config.ray_ao_filter=config.ray_gi=config.ray_gi_filter=config.ray_tracing;
                auto shot=[&](float shift,bool ui=false) {
                    auto view=scene;
                    auto& c=view.camera;
                    c.position.x+=shift*c.view[0];
                    c.position.y+=shift*c.view[4];
                    c.position.z+=shift*c.view[8];
                    for(int i=0;i<3;++i)c.frame0[12+i]+=shift*c.view[i*4];
                    c.view[12]-=shift;
                    renderer.apply_settings(config);
                    renderer.render(view,ui?std::span<const pusu::InterfaceQuad>(bar):std::span<const pusu::InterfaceQuad>{});
                    if(!renderer.vulkan()->frame_ready())throw std::runtime_error("Missing temporal frame");
                    screenshot(window,renderer.vulkan());
                    if(!renderer.present())throw std::runtime_error("Temporal present failed");
                };
                for(int scale:{100,67}) {
                    config.temporal_upscale=false;
                    config.render_scale=scale;
                    shot(0);shot(2);shot(0);
                }
                config.temporal_upscale=true;
                shot(0);shot(2,true);shot(0);
                shot(56);shot(0);shot(2);shot(0);
                renderer.render_loading(bar);
                if(!renderer.present())throw std::runtime_error("Loading present failed");
                shot(0);
            }
            break;
        }
"""


def replay(binary, data, run, msaa, temporal=False, rt=False):
    settings = run / "settings.ini"
    settings.write_text(f"renderer=vulkan\nwidth=1024\nheight=768\nvsync=0\nray_tracing={int(rt)}\n"
                        f"msaa={msaa}\nbloom=1\ngamma=1.2\n")
    env = dict(os.environ, TMPDIR=str(run), XDG_DATA_HOME=str(run), XDG_CONFIG_HOME=str(run),
               XDG_CACHE_HOME=str(run), SDL_AUDIODRIVER="dummy", VK_LOADER_DEBUG="layer",
               VK_INSTANCE_LAYERS="VK_LAYER_KHRONOS_validation", VK_LAYER_VALIDATE_SYNC="1")
    log = run / "game.log"
    if temporal:
        env["PUSU_CHECK_TEMPORAL"] = "1"
    with log.open("w") as stream:
        subprocess.run([binary, "--data", data, "--chapter", "2", "--settings", settings],
                       env=env, stdout=stream, stderr=subprocess.STDOUT, check=True, timeout=300)
    text = log.read_text(errors="replace")
    if ('Inserted device layer "VK_LAYER_KHRONOS_validation"' not in text
            or any(error in text for error in ("Validation Error", "SYNC-HAZARD", "VUID-"))):
        raise RuntimeError(f"Missing or failed Vulkan validation in {log}")
    paths = sorted(run.glob("pusu-chapter-*/pusu/screenshots/pusu-*.png"))
    images = [Image.open(path).convert("RGB") for path in paths]
    if len(images) != (44 if temporal else 16) or any(im.size != (1024, 768) or not im.getbbox() for im in images):
        raise RuntimeError("Missing, empty or incorrectly sized readback")
    # With bloom and gamma enabled the loading bar must respond to the HDR routing change.
    if not ImageChops.difference(images[8], images[12]).getbbox():
        raise RuntimeError("Identical SDR and HDR composition. Check for stale settings headers.")
    for start in range(0, 16, 4):
        base, medium, half, restored = images[start:start+4]
        if ImageChops.difference(base, restored).getbbox():
            raise RuntimeError(f"Failed native restoration at index {start}")
        for scaled in (medium, half):
            changed = bool(ImageChops.difference(base, scaled).getbbox())
            if changed != (start < 8):
                raise RuntimeError(f"Expected only world captures to change at index {start}")
    metrics = []
    if temporal:
        import numpy as np
        for start in (16, 30):
            frames = [np.asarray(im, dtype=np.float32) for im in images[start:start+14]]
            if any(not np.array_equal(frames[3], frames[i]) for i in (6,10,13)):
                raise RuntimeError(f"Temporal reset failed at {start}")
            if np.array_equal(frames[7], frames[11]) or not np.array_equal(frames[8], frames[12]):
                raise RuntimeError(f"UI contamination at {start}")
            changed = int(np.any(frames[5]!=frames[8],axis=2).sum())
            errors = [float(np.mean((frames[i]-frames[2])**2)) for i in (5,8)]
            metrics.append(dict(hdr=start==30, changed=changed, spatial_mse=errors[0], temporal_mse=errors[1]))
            print(metrics[-1], flush=True)
            if not changed or errors[1] >= errors[0]:
                raise RuntimeError(f"No reconstruction improvement at {start}")
    return {"msaa": msaa, "rt":rt, "temporal":metrics, "captures": [str(path) for path in paths],
            "targets": [line for line in text.splitlines() if line.startswith("Scale ")]}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("data", type=Path)
    parser.add_argument("output", type=Path, help="New evidence directory")
    parser.add_argument("--msaa", type=int, default=0)
    parser.add_argument("--temporal", action="store_true")
    parser.add_argument("--rt", action="store_true")
    args = parser.parse_args()
    src = Path(__file__).resolve().parents[1] / "src"
    if max((src / name).stat().st_mtime_ns for name in ("settings.hpp", "renderer_vulkan.hpp")) > (
            args.build / "libpusu_runtime.a").stat().st_mtime_ns:
        raise RuntimeError("Rebuild pusu-game after changing settings or Vulkan headers")
    out = args.output.resolve()
    out.mkdir(mode=0o700, parents=True)
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        binary = build_probe(args.build.resolve(), Path(tmp), PROBE, fixed_step=True)
        result = replay(binary, args.data.resolve(), out, args.msaa, args.temporal, args.rt)
    (out / "report.json").write_text(json.dumps(result, indent=2) + "\n")

"""Validate temporal Vulkan AO and optional diffuse GI on an isolated display using Harabe, Pillow and NumPy."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile

import numpy as np
from PIL import Image

from ray_ao import build_probe

PROBE = r"""
        static unsigned frames{};
        if (scene.level && ++frames == 120) {
            auto cfg=settings;
            auto capture=[&](const auto& view, const std::string& name) {
                renderer.apply_settings(cfg);
                renderer.render(view, interface.draw_data());
                auto* vk=renderer.vulkan();
                if(!vk->frame_ready())throw std::runtime_error("No AO frame");
                int w{},h{};
                vk->scene_size(w,h);
                if(cfg.ray_ao_filter&&cfg.ray_ao) {
                    std::vector<float> guide(std::size_t(w)*h*4);
                    vk->readback_ao(guide);
                    auto file=std::filesystem::path(std::getenv("TMPDIR"))/(name+".guide");
                    auto* f=std::fopen(file.c_str(),"wb");
                    if(!f)throw std::runtime_error("AO output unavailable");
                    auto n=std::fwrite(guide.data(),sizeof(float),guide.size(),f);
                    if(std::fclose(f)||n!=guide.size())throw std::runtime_error("Incomplete AO evidence");
                }
                auto path=screenshot(window,vk);
                std::filesystem::rename(path,std::filesystem::path(std::getenv("TMPDIR"))/(name+".png"));
                if(!renderer.present())throw std::runtime_error("AO presentation failed");
            };
            cfg.ray_ao=false;
            cfg.ray_ao_filter=false;
            capture(scene,"off");
            cfg.ray_ao_filter=true;
            cfg.ray_gi_filter=cfg.ray_gi;
            capture(scene,"inactive");
            cfg.ray_ao=true;
            cfg.ray_ao_filter=false;
            capture(scene,"control");
            cfg.ray_ao_filter=true;
            if(cfg.ray_gi) {
                cfg.ray_gi_filter=false;
                capture(scene,"unfiltered");
                cfg.ray_gi_filter=true;
            }
            for(int i=0;i<16;++i)capture(scene,"fixed"+std::to_string(i));
            // Shift the actual skinned draws sideways without advancing the camera.
            // Background newly uncovered by the actor must have no borrowed history.
            auto moved=scene;
            std::vector<pusu::RenderObject> objects(scene.objects.begin(),scene.objects.end());
            for(auto& object:objects)if(!object.bones.empty())
                for(int i=0;i<3;++i)object.transform[12+i]+=24*scene.camera.view[i*4];
            moved.objects=objects;
            capture(moved,"actor");
            capture(scene,"actor_return");
            auto translate=[&](float amount) {
                auto shifted=scene;
                auto& c=shifted.camera;
                c.position.x+=amount*c.view[0];
                c.position.y+=amount*c.view[4];
                c.position.z+=amount*c.view[8];
                for(int i=0;i<3;++i)c.frame0[12+i]+=amount*c.view[i*4];
                c.view[12]-=amount;
                return shifted;
            };
            for(int i=1;i<=4;++i)capture(translate(i*2),"move"+std::to_string(i));
            capture(translate(56),"cut");
            capture(scene,"return");
            cfg.render_scale=67;
            capture(scene,"scaled");
            cfg.render_scale=100;
            capture(scene,"restored");
            if(cfg.ray_gi) {
                cfg.ray_gi_second_bounce=true;
                capture(scene,"bounce");
                cfg.ray_gi_second_bounce=false;
                cfg.ray_gi_filter=false;
                capture(scene,"unfiltered2");
            }
            cfg.ray_ao_filter=false;
            capture(scene,"control2");
            break;
        }
"""


def evaluate(root, gi=False):
    def image(name):
        return np.asarray(Image.open(root / (name + ".png")).convert("RGB"), dtype=np.int16)

    diffuse = {}

    def guide(name):
        size = (515, 686) if name == "scaled" else (768, 1024)
        rgba = np.fromfile(root / (name + ".guide"), dtype="<f4").reshape(*size, 4)
        valid = rgba[:, :, 3] > 0
        if gi:
            packed = rgba[:, :, [0, 2, 3]]
            if (packed < 0).any() or (packed >= 2**24).any() or (packed != np.floor(packed)).any():
                raise RuntimeError(f"Invalid joint guide in {name}")
            if name.startswith("fixed"):
                diffuse[name] = .20 * (np.floor(packed / 65536) / 255)**2
            x = packed[:, :, 0] % 65536
            rgba[:, :, 0] = np.where(valid, np.floor(x / 2048) + .35 + .15 * (x % 2048) / 2047, 0)
        age = np.floor(rgba[:, :, 0])
        ao = (rgba[:, :, 0] - age) * 2
        if not np.isfinite(rgba).all() or not valid.any():
            raise RuntimeError(f"Invalid receiver data in {name}")
        if (age[valid] < 1).any() or (age[valid] > 24).any() or (age[~valid] != 0).any():
            raise RuntimeError(f"Invalid history age in {name}")
        if ao[valid].min() < .6999 or ao.max() > 1.0001:
            raise RuntimeError(f"Visibility out of range in {name}")
        return age, ao

    if not np.array_equal(image("off"), image("inactive")):
        raise RuntimeError("Filter changed the scene with AO disabled")
    if not np.array_equal(image("control"), image("control2")):
        raise RuntimeError("Baseline AO failed to restore")
    if np.array_equal(image("control"), image("fixed15")):
        raise RuntimeError("Temporal AO had no visible effect")
    for name in ("fixed0", "cut", "return", "scaled", "restored"):
        if guide(name)[0].max() != 1:
            raise RuntimeError(f"Failed to reset history at {name}")
    if not np.array_equal(image("fixed0"), image("return")):
        raise RuntimeError("Stale scene history after camera cut")
    fixed = [guide("fixed" + str(i)) for i in range(16)]
    if fixed[-1][0].max() != 16:
        raise RuntimeError("No fixed-view accumulation")
    actor = guide("actor")[0]
    restored = guide("actor_return")[0]
    revealed = (fixed[-1][0] == 0) & (actor > 0)
    revealed_again = (actor == 0) & (restored > 0)
    if not revealed.any() or not revealed_again.any():
        raise RuntimeError("No background exposed by the animated mesh")
    if (actor[revealed] != 1).any() or (restored[revealed_again] != 1).any():
        raise RuntimeError("History leaked through the moving mesh")
    deltas = [np.abs(b[1]-a[1]).mean() for a, b in zip(fixed, fixed[1:])]
    if not 0 < np.mean(deltas[-3:]) < np.mean(deltas[:3]):
        raise RuntimeError("Fixed-view AO did not stabilize")
    movement = []
    for i in range(1, 5):
        age, _ = guide("move" + str(i))
        accepted, fresh = int((age > 1).sum()), int((age == 1).sum())
        if not accepted or not fresh:
            raise RuntimeError(f"No reprojection or no disocclusion at step {i}")
        movement.append(dict(reused=accepted, fresh=fresh))
    metrics = {}
    if gi:
        if guide("bounce")[0].max() != 1 or not np.array_equal(image("unfiltered"), image("unfiltered2")):
            raise RuntimeError("History leaked across a diffuse mode change")
        changed = int(np.any(image("unfiltered") != image("fixed0"), axis=2).sum())
        steps = [np.abs(diffuse[f"fixed{i}"] - diffuse[f"fixed{i-1}"]).mean() for i in range(1,16)]
        metrics = dict(gi_initial=float(np.mean(steps[:3])), gi_final=float(np.mean(steps[-3:])), gi_changed=changed)
        if not changed or not 0 < metrics["gi_final"] < metrics["gi_initial"]:
            raise RuntimeError(f"No diffuse stabilization: {metrics}")
    return dict(**metrics, initial_delta=float(np.mean(deltas[:3])), final_delta=float(np.mean(deltas[-3:])),
                age16=int((fixed[-1][0] == 16).sum()), movement=movement,
                revealed=int(revealed.sum()), revealed_again=int(revealed_again.sum()))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("data", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--msaa", default=0, type=int)
    parser.add_argument("--gi", action="store_true")
    args = parser.parse_args()
    root = args.output.resolve()
    root.mkdir(mode=0o700, parents=True)
    settings = root / "settings.ini"
    settings.write_text(f"renderer=vulkan\nwidth=1024\nheight=768\nmsaa={args.msaa}\nvsync=0\n"
                        "ray_tracing=1\nray_ao=1\nray_ao_filter=0\nray_reflections=0\nray_shadows=0\n"
                        f"virtual_light_enabled=0\nray_gi={int(args.gi)}\nray_contacts=0\nray_area_lights=0\n")
    env = dict(os.environ, TMPDIR=str(root), XDG_CONFIG_HOME=str(root), XDG_DATA_HOME=str(root),
               XDG_CACHE_HOME=str(root), SDL_AUDIODRIVER="dummy", VK_LOADER_DEBUG="layer",
               VK_INSTANCE_LAYERS="VK_LAYER_KHRONOS_validation", VK_LAYER_VALIDATE_SYNC="1")
    log = root / "game.log"
    with tempfile.TemporaryDirectory(dir=root) as tmp, log.open("w") as stream:
        game = build_probe(args.build.resolve(), Path(tmp), PROBE, fixed_step=True)
        subprocess.run([game, "--data", args.data.resolve(), "--settings", settings, "--chapter", "2"],
                       env=env, stdout=stream, stderr=subprocess.STDOUT, timeout=300, check=True)
    text = log.read_text(errors="replace")
    if ('Inserted device layer "VK_LAYER_KHRONOS_validation"' not in text
            or any(error in text for error in ("Validation Error", "SYNC-HAZARD", "VUID-"))):
        raise RuntimeError(f"Missing or failed Vulkan validation in {log}")
    result = evaluate(root, args.gi)
    (root / "metrics.json").write_text(json.dumps(result, indent=2) + "\n")
    print(result)

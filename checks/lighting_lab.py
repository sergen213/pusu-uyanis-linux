"""Opt-in photometric checks. Requires a private display, Vulkan RT + validation, Ninja build, retail data and Pillow."""
import argparse
import json
import math
import os
from pathlib import Path
import subprocess
import tempfile

from PIL import Image
from ray_ao import build_probe


# Opposite phases isolate the point at .25 and 1.25 s and the rectangle at .75 s.
# At peak the point has intensity pi * 64^2 / 2, and moves from x=0 to x=-96.
LIGHTS = """* point -48 0 64 6500 3216.990877 move 67.882251 0 0 0.5 pulse 1 1
* rect 96 0 96 6500 5 12 0 0 0 -20 0 pulse 3 1
"""
MATERIALS = """lab/matte 1 0 1 0
lab/glass 0.04 0 1.5 0
lab/mirror 0.04 1 1.5 0
lab/brushed 0.45 1 1.5 0
lab/yellow 1 0 1 0
lab/lamp 1 0 1 0.75
"""

# Borrow the real device, render path, material admission and game screenshot code.
# Only the scene is replaced. Do not put synthetic assets in the imported game tree.
PROBE = r"""
        if (scene.level) {
            auto* vk = renderer.vulkan();
            if (!vk || !renderer.hardware().hardware_ray_tracing || !settings.ray_tracing)
                throw std::runtime_error("Lighting lab requires Vulkan hardware ray queries");
            std::cerr << "Lab gpu " << renderer.hardware().renderer << '\n'
                      << "Lab driver " << renderer.hardware().version << '\n';
            auto options = original_options;
            options.motion_blur = false;
            options.reflections = true;
            renderer.apply_original_options(options);
            auto config = settings;
            auto material = [](const char* name, std::uint8_t value, const char* image = "$whiteimage") {
                pusu::Material m;
                m.name = name;
                m.cull = pusu::MaterialCull::none;
                m.fog = true;
                auto& pass = m.passes.emplace_back();
                pass.texture.kind = pusu::MaterialTextureKind::image;
                pass.texture.image = image;
                pass.source_mode = pusu::MaterialSourceMode::image;
                pass.depth_write = true;
                pass.rgb_gen = pusu::MaterialRgbGen::constant;
                pass.color = {value, value, value, 255};
                return m;
            };
            // Constant modulation represents baked light. The texture is the reflectance.
            const auto matte = material("lab/matte", 64), gray = material("lab/matte", 188);
            const auto glass = material("lab/glass", 188), mirror = material("lab/mirror", 0);
            const auto brushed = material("lab/brushed", 0), black = material("lab/matte", 0);
            const auto yellow = material("lab/yellow", 0, "yellowimage");
            const auto lamp = material("lab/lamp", 0, "yellowimage");
            auto cutout = black;
            cutout.passes[0].alpha_test = pusu::MaterialAlphaTest::ge128;
            cutout.passes[0].color[3] = 0;
            auto quad = [](float x, float y) {
                pusu::Mesh mesh;
                mesh.bounds = {{-x,-y,0}, {x,y,0}};
                mesh.positions = {{-x,-y,0}, {x,-y,0}, {x,y,0}, {-x,y,0}};
                mesh.normals.assign(4, {0,0,1});
                mesh.texcoords = {{0,0}, {1,0}, {1,1}, {0,1}};
                // The acceleration structure drops degenerate triangles. Both
                // halves must still shade correctly after leading and interior gaps.
                mesh.indices = {0,0,0, 0,1,2, 1,1,1, 2,2,3, 0,2,3, 3,3,3};
                return mesh;
            };
            auto panel = [](const pusu::Mesh& mesh, const pusu::Material& m, float x, float z) {
                pusu::RenderObject obj;
                obj.mesh = &mesh;
                obj.material_override = &m;
                obj.transform[12] = x;
                obj.transform[14] = z;
                return obj;
            };
            pusu::Level room;
            pusu::RenderScene lab;
            lab.level = &room;
            lab.generation = scene.generation + 1;
            lab.gameplay_frame = true;
            lab.time_seconds = .25;
            auto orbit = [&](float degrees) {
                const float a = degrees * pusu::pi / 180, x = std::sin(a), z = std::cos(a);
                lab.camera.position = {160*x, 0, 160*z};
                lab.camera.frame0 = {z,0,-x,0, 0,1,0,0, x,0,z,0, 160*x,0,160*z,1};
                lab.camera.view = pusu::inverse_rigid(lab.camera.frame0);
                lab.camera.reference_fov_degrees = 90;
            };
            orbit(0);
            const auto floor_mesh = quad(320,240), shade = quad(20,80);
            std::array<pusu::RenderObject, 3> objects{};
            auto& floor = objects[0];
            auto& wall = objects[1];
            auto& card = objects[2];
            floor = panel(floor_mesh, matte, 0, 0);
            auto capture = [&](const std::string& name, int debug, unsigned count) {
                lab.objects = std::span(objects).first(count);
                lab.tick_milliseconds = std::uint32_t(lab.time_seconds * 1000);
                config.rt_debug = debug;
                renderer.apply_settings(config);
                pusu::service_loading_events();
                renderer.render(lab, {});
                int w{}, h{};
                vk->scene_size(w,h);
                if (!vk->frame_ready() || w != 640 || h != 480 || w != drawable_width || h != drawable_height)
                    throw std::runtime_error("Lighting lab needs a complete native 640x480 frame");
                auto path = screenshot(window, vk);
                std::filesystem::rename(path, std::filesystem::temp_directory_path() / (name + ".png"));
                if (!renderer.present()) throw std::runtime_error("Lighting lab present failed");
            };
            capture("point", 7, 1);
            capture("lit", 0, 1);
            config.ray_area_lights = false;
            capture("baked", 0, 1);
            config.ray_area_lights = true;
            floor.transform[14] = -64;
            capture("twice-distance", 7, 1);
            floor.transform[14] = 0;
            // At z=40 this screen's projected shadow spans x=53..160, but the
            // screen itself projects to x=27..80. Sample the floor at x=105.
            wall = panel(shade, black, 40, 40);
            capture("shadow-right", 7, 2);
            wall.transform[12] = -40;
            capture("shadow-left", 7, 2);
            config.ray_shadows = false;
            capture("shadows-off", 7, 2);
            config.ray_shadows = true;
            wall.material_override = &cutout;
            capture("cutout", 7, 2);

            lab.time_seconds = .75;
            // A blocker edge at x=z is aligned with the source centre at x=z=96.
            wall = panel(shade, black, 44, 24);
            capture("penumbra-near", 10, 2);
            wall.transform[12] = 68;
            wall.transform[14] = 48;
            capture("penumbra-far", 10, 2);
            capture("penumbra-repeat", 10, 2);

            lab.time_seconds = 1.25;
            capture("point-moved", 7, 1);
            // Lamp at (-96,0,64). A 32-high divider occludes the origin but
            // not the upper part of the yellow wall across the corner.
            const auto divider = quad(180,16), bounce = quad(180,64);
            wall = panel(divider, black, 0, 0);
            wall.transform = {0,1,0,0, 0,0,1,0, 1,0,0,0, -32,0,16,1};
            card = panel(bounce, yellow, 0, 0);
            card.transform = {0,-1,0,0, 0,0,1,0, -1,0,0,0, 20,0,64,1};
            capture("corner-direct", 7, 3);
            config.ray_gi = true;
            capture("corner-gi", 8, 3);
            capture("corner-without-reflector", 8, 2);
            config.ray_area_lights = false;
            capture("corner-dark", 8, 3);
            card.material_override = &lamp;
            capture("corner-emitter", 8, 3);
            capture("emitter-lit", 0, 3);
            config.ray_gi = false;
            capture("emitter-gi-off", 0, 3);
            floor.material_override = &lamp;
            capture("emission", 12, 1);

            // A horizontal sun cannot directly light this floor. Put the
            // occluder to the side of the eye ray, across all medium samples.
            floor.material_override = &black;
            lab.fog.enabled = true;
            lab.fog.mode = 0x800;
            lab.fog.density = 0.005f;
            config.virtual_light_enabled = true;
            config.virtual_light_elevation = 0;
            config.virtual_light_azimuth = 0;
            config.virtual_light_strength = .5f;
            config.rt_volume = false;
            capture("fog-only", 0, 1);
            config.rt_volume = true;
            capture("fog-lit", 0, 1);
            wall = panel(floor_mesh, black, 0, 200);
            wall.transform = {0,1,0,0, 0,0,1,0, 1,0,0,0, 96,0,80,1};
            capture("fog-blocked", 0, 2);
            lab.fog.enabled = false;
            config.virtual_light_enabled = config.rt_volume = false;

            // All visible material here is dielectric. The gray radiance card
            // lies behind the camera at normal incidence, not in screen space.
            const auto environment = quad(1600,1000), patch = quad(32,32);
            wall = panel(environment, gray, 0, 200);
            floor.material_override = &glass;
            config.ray_reflections = true;
            capture("normal", 9, 2);
            capture("energy-normal", 0, 2);
            orbit(75);
            capture("grazing", 9, 2);
            capture("energy-grazing", 0, 2);
            orbit(0);
            wall = panel(patch, gray, 0, 200);
            wall.culling_transform = &wall.transform;
            floor.material_override = &mirror;
            capture("mirror", 9, 2);
            capture("mirror-no-card", 9, 1);
            config.ray_reflections = false;
            capture("mirror-off", 9, 2);
            config.ray_reflections = true;
            floor.material_override = &brushed;
            capture("brushed", 9, 2);
            config.ray_reflections = false;

            // A long gray strip intercepts a known fraction of the cosine hemisphere.
            const auto strip = quad(200,4000);
            wall = panel(strip, gray, 0, 200);
            floor.material_override = &matte;
            config.rt_quality = 5;
            config.ray_gi = true;
            config.rt_samples = 1;
            for (int i=0; i<8; ++i) capture("reference-" + std::to_string(i), 8, 2);

            config.rt_quality = 4;
            config.ray_gi = false;
            config.auto_exposure = true;
            config.adaptation_speed = 3;
            capture("meter-dark", 0, 1);
            floor.material_override = &gray;
            for (int ms : {33, 350, 750, 1150}) {
                lab.time_seconds = 1.25 + ms * .001;
                capture("meter-" + std::to_string(ms), 0, 1);
            }
            break;
        }
"""


def decode(x):
    return x / 12.92 if x <= .04045 else ((x + .055) / 1.055) ** 2.4


LINEAR = [decode(i / 255) for i in range(256)]


def measure(out):
    results = {}

    def check(label, passed, **values):
        results[label] = {"pass": passed, **values}

    def pixels(name, box, channel="R"):
        with Image.open(out / (name + ".png")) as image:
            return image.crop(box).getchannel(channel).tobytes()

    # 90-degree horizontal FOV and 160 units of camera height: 2 px per unit.
    def mean(name, x=0, channel="R", radius=5):
        cx = 320 + 2*x
        data = pixels(name, (cx-radius, 240-radius, cx+radius, 240+radius), channel)
        return sum(LINEAR[v] for v in data) / len(data)

    near, far = mean("point"), mean("twice-distance")
    check("inverse_square", .42 < near < .52 and abs(near - 4*far) < .025, near=near, far=far)
    lit, baked = mean("lit"), mean("baked")
    check("single_direct_contribution", abs(baked - LINEAR[64]) < .005 and abs(lit - baked - near) < .012,
          baked=baked, lit=lit, direct=near)
    moved, old, new = mean("point-moved", -96), mean("point-moved"), mean("point", -96)
    check("moving_light", moved > 3*new > 0 and near > 3*old > 0, moved=moved, old_site=old, new_site_before=new)
    for sign, side, other in ((1, "right", "left"), (-1, "left", "right")):
        blocked, clear = (mean("shadow-" + s, sign*105) for s in (side, other))
        check("moving_shadow_" + side, blocked < .001 and clear > .03, blocked=blocked, clear=clear)
    off, cutout = mean("shadows-off", -105), mean("cutout", -105)
    check("shadow_bypass_and_alpha", off > .03 and abs(cutout - off) < .002, shadows_off=off, cutout=cutout)

    def width(name):
        # Visibility is already linear. Measure the 10–90% transition, in world units.
        data = pixels(name, (280, 176, 360, 304))
        profile = [sum(data[x::80]) / (128*255) for x in range(80)]
        return sum(.1 < v < .9 for v in profile) / 2, profile[0], profile[-1]

    w1, left1, right1 = width("penumbra-near")
    w2, left2, right2 = width("penumbra-far")
    # Geometric support is 24*h/(96-h), i.e. 8 and 24 units for h=24 and 48.
    check("penumbra_growth", min(left1, left2) > .98 and max(right1, right2) < .02 and
          5 < w1 < 8 and 16 < w2 < 23 and 2.5*w1 < w2 < 3.5*w1,
          width_near=w1, width_far=w2, lit=[left1,left2], umbra=[right1,right2])
    region = (280, 176, 360, 304)
    delta = max(abs(a-b) for a, b in zip(pixels("penumbra-far", region), pixels("penumbra-repeat", region)))
    check("stationary_shadow", delta == 0, max_code_change=delta)

    direct, red, blue = mean("corner-direct"), mean("corner-gi"), mean("corner-gi", channel="B")
    dark, missing = mean("corner-dark"), mean("corner-without-reflector")
    check("indirect_around_corner", max(direct, dark, missing) < .001 and red > .01 and red > 1.8*blue > 0,
          direct=direct, indirect_red=red, indirect_blue=blue, light_off=dark, wall_removed=missing)
    emission, bounce = mean("emission"), mean("corner-emitter")
    on, off = mean("emitter-lit"), mean("emitter-gi-off")
    check("emission", .6 < emission < .8 and bounce > .06 and on > off + .008,
          emission=emission, indirect=bounce, final=on, gi_off=off)

    clear, scattering, shadow = mean("fog-only"), mean("fog-lit"), mean("fog-blocked")
    check("volume_visibility", scattering > clear + .01 and abs(shadow - clear) < .002,
          without_scattering=clear, open=scattering, occluded=shadow)
    normal, grazing = mean("normal"), mean("grazing")
    gray = LINEAR[188]
    expected = gray * (.04 + .96*(1 - math.cos(math.radians(75)))**5)
    check("dielectric_fresnel", abs(normal - .04*gray) < .003 and abs(grazing - expected) < .015,
          normal=normal, grazing=grazing, expected_normal=.04*gray, expected_grazing=expected)
    energy = [mean("energy-" + angle) for angle in ("normal", "grazing")]
    check("uniform_radiance_conservation", all(abs(e - gray) < .008 for e in energy), measured=energy, input=gray)
    mirror, absent, disabled = (mean(name) for name in ("mirror", "mirror-no-card", "mirror-off"))
    check("offscreen_reflection", mirror > .4 and max(absent, disabled) < .001,
          reflected=mirror, card_removed=absent, reflections_off=disabled)

    def fringe(name):
        # The mirror image ends at ±14.2 world units. Measure only outside it.
        n = 0
        total = 0
        for box in ((200,120,280,360), (360,120,440,360), (280,120,360,200), (280,280,360,360)):
            data = pixels(name, box)
            total += sum(LINEAR[v] for v in data)
            n += len(data)
        return total/n

    sharp, broad, peak = fringe("mirror"), fringe("brushed"), mean("brushed")
    check("rough_reflection_spread", sharp < .001 and broad > .003 and peak < mirror*.8,
          mirror_fringe=sharp, brushed_fringe=broad, mirror_peak=mirror, brushed_peak=peak)

    # Cosine-weighted directions have marginal slope CDF (1+s/sqrt(1+s²))/2.
    # The strip subtends slopes [-1,1]; the finite ends and ±12 unit ROI each
    # perturb its 1/sqrt(2) coverage by less than 0.3 percentage points.
    expected = .95 * gray / math.sqrt(2)
    total = [0.] * (48*48)
    errors = []
    for i in range(8):
        for k, code in enumerate(pixels(f"reference-{i}", (296,216,344,264))):
            total[k] += LINEAR[code]
        errors.append(math.sqrt(sum((v/(i+1) - expected)**2 for v in total) / len(total)))
    average = sum(total) / (8*len(total))
    check("reference_convergence", abs(average - expected) < .018 and errors[-1] < .55*errors[0],
          expected=expected, average=average, accumulated_rmse=errors)
    adaptation = [mean(f"meter-{ms}") for ms in (33, 350, 750, 1150)]
    dark = mean("meter-dark")
    check("exposure_transition", .08 < dark < .15 and all(a > b for a, b in zip(adaptation, adaptation[1:])) and
          adaptation[0] > .55 and .24 < adaptation[-1] < .33, initial=dark, bright_step=adaptation)
    return results


def run(binary, data, out):
    settings = out / "settings.ini"
    settings.write_text("renderer=vulkan\nwidth=640\nheight=480\nvsync=0\nmsaa=0\ngamma=1\nbloom=0\n"
                        "ray_tracing=1\nrt_quality=4\nrt_samples=16\nhdr_tonemapping=1\nsky_strength=0\n"
                        "ray_area_lights=1\nray_shadows=1\nray_reflections=0\nray_gi=0\nray_ao=0\n")
    lights, materials = out / "lights.txt", out / "materials.txt"
    lights.write_text(LIGHTS)
    materials.write_text(MATERIALS)
    env = dict(os.environ, TMPDIR=str(out), XDG_DATA_HOME=str(out), XDG_CONFIG_HOME=str(out),
               XDG_CACHE_HOME=str(out), PUSU_LIGHTS=str(lights), PUSU_MATERIALS=str(materials),
               SDL_AUDIODRIVER="dummy", VK_LOADER_DEBUG="layer", VK_LAYER_VALIDATE_SYNC="1",
               VK_INSTANCE_LAYERS="VK_LAYER_KHRONOS_validation")
    log = out / "game.log"
    with log.open("w") as stream:
        result = subprocess.run([binary, "--data", data, "--chapter", "2", "--settings", settings],
                                env=env, stdout=stream, stderr=subprocess.STDOUT, timeout=300)
    text = log.read_text(errors="replace")
    if result.returncode or 'Inserted device layer "VK_LAYER_KHRONOS_validation"' not in text or any(
            error in text for error in ("Validation Error", "SYNC-HAZARD", "VUID-", "PUSU_LIGHTS:")):
        raise RuntimeError(f"Lighting lab launch or validation failed: {log}")
    return dict(line[4:].split(" ", 1) for line in text.splitlines() if line.startswith("Lab "))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("build", "data", "out"):
        parser.add_argument("--" + key, type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(mode=0o700, parents=True)
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        probe = build_probe(args.build.resolve(), Path(tmp), PROBE, fixed_step=True)
        device = run(probe, args.data.resolve(), out)
    checks = measure(out)
    report = json.dumps({**device, "native": [640,480], "checks": checks}, indent=2)
    (out / "report.json").write_text(report + "\n")
    print(report)
    failed = [key for key, check in checks.items() if not check["pass"]]
    if failed:
        raise SystemExit("Failed: " + ", ".join(failed))

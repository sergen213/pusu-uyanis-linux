"""Opt-in Vulkan AO, indirect diffuse and contact shadow replay. Requires a display, validation layer, Ninja build, retail data and Pillow."""
import argparse
import json
import os
from pathlib import Path
import shlex
import subprocess
import tempfile


# Compile an isolated test driver so the shipped game never exposes frame freezing.
# Repeat all eight lighting combinations before advancing the world, UI, inputs or history again.
ANCHOR = "        renderer.render(scene, interface.draw_data());"
BUILD_COUNTER = r"""
#include <vulkan/vulkan.h>
#include <string_view>
static PFN_vkCmdBuildAccelerationStructuresKHR real_build;
static unsigned top_builds, bottom_builds;
static void count_build(VkCommandBuffer cmd, uint32_t n, const VkAccelerationStructureBuildGeometryInfoKHR* info,
                        const VkAccelerationStructureBuildRangeInfoKHR* const* ranges) {
    for (unsigned i=0; i<n; ++i)
        if (info[i].type==VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR) ++top_builds;
        else ++bottom_builds;
    real_build(cmd,n,info,ranges);
}
extern "C" PFN_vkVoidFunction __real_vkGetDeviceProcAddr(VkDevice,const char*);
extern "C" PFN_vkVoidFunction __wrap_vkGetDeviceProcAddr(VkDevice device,const char* name) {
    auto fn=__real_vkGetDeviceProcAddr(device,name);
    if (!fn || std::string_view(name)!="vkCmdBuildAccelerationStructuresKHR") return fn;
    real_build=reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(fn);
    return reinterpret_cast<PFN_vkVoidFunction>(count_build);
}
"""
PROBE = r"""
        static unsigned frames{};
        if (scene.level && ++frames == 120) {
            auto config = settings;
            if (!config.ray_ao || !config.ray_gi || !config.ray_contacts || config.virtual_light_enabled || config.ray_shadows || config.ray_reflections)
                throw std::runtime_error("Unexpected AO test settings");
            std::cerr << "AO device " << renderer.hardware().renderer << '\n'
                      << "AO tick " << scene.tick_milliseconds << '\n'
                      << "AO rays " << int(config.ray_tracing) << '\n';
            auto capture = [&](const auto& view, int mask) {
                config.ray_ao = (mask & 1) != 0;
                config.ray_gi = (mask & 2) != 0;
                config.ray_gi_second_bounce = (mask & 8) != 0;
                config.ray_contacts = (mask & 4) != 0;
                renderer.apply_settings(config);
                renderer.render(view, interface.draw_data());
                if (!renderer.vulkan()->frame_ready()) throw std::runtime_error("AO frame unavailable");
                screenshot(window, renderer.vulkan());
                if (!renderer.present()) throw std::runtime_error("AO present failed");
            };
            for (int mask : {0, 1, 2, 3, 3, 2, 1, 0}) capture(scene, mask);
            // The normal camera cuts off the player's feet. Lower the test view
            // only, keeping the same animation pose and the same simulation tick.
            auto ground = scene;
            ground.camera.position.z -= 58;
            ground.camera.frame0[14] -= 58;
            for (int i=0;i<3;++i) ground.camera.view[12+i] += 58*ground.camera.view[8+i];
            for (int mask : {0, 1, 2, 3, 4, 5, 6, 7, 7, 6, 5, 4, 3, 2, 1, 0}) capture(ground, mask);
            // Both frame slots now hold this pose. Count calls on the actual Vulkan path.
            if (config.ray_tracing && (!top_builds || !bottom_builds))
                throw std::runtime_error("Missing acceleration builds on animated replay");
            top_builds=bottom_builds=0;
            for (int frame=0; frame<16; ++frame) capture(ground, 2);
            if (top_builds || bottom_builds) throw std::runtime_error("Redundant builds at fixed pose");
            // Cross the existing virtual-light controls with material reflections.
            for (int mode : {0,1,2,3,4,5,5,4,3,2,1,0}) {
                config.virtual_light_enabled = mode % 3 != 0;
                config.ray_shadows = mode % 3 == 2;
                config.ray_reflections = mode >= 3;
                capture(scene, 0);
            }
            for (int mask : {8, 2, 10, 3, 11, 11, 3, 10, 2, 8}) capture(scene, mask);
            if (config.ray_tracing) {
                auto moved=scene;
                std::vector<pusu::RenderObject> actors(scene.objects.begin(),scene.objects.end());
                for (auto& actor : actors) if (!actor.bones.empty()) actor.transform[12]+=1;
                moved.objects=actors;
                top_builds=bottom_builds=0;
                renderer.render(moved,interface.draw_data());
                if (!renderer.present() || top_builds!=1 || bottom_builds)
                    throw std::runtime_error("Transform-only motion must update only the TLAS");
                // The other slot still holds the original transforms. Move bones only.
                std::copy(scene.objects.begin(),scene.objects.end(),actors.begin());
                std::vector<std::vector<pusu::Matrix>> poses;
                for (auto& actor : actors) if (!actor.bones.empty()) {
                    auto& pose=poses.emplace_back(actor.bones.begin(),actor.bones.end());
                    for (auto& bone : pose) bone[12]+=1;
                    actor.bones=pose;
                }
                top_builds=bottom_builds=0;
                renderer.render(moved,interface.draw_data());
                if (!renderer.present() || top_builds!=1 || !bottom_builds)
                    throw std::runtime_error("Pose-only motion must update both levels");
            }
            break;
        }
"""


def build_probe(build, scratch, probe=PROBE, *, fixed_step=False, loading_probe="", prefix=None, wraps=(), edits=()):
    """prefix: code placed before game_main.cpp; wraps: symbols linked with -Wl,--wrap=NAME;
    edits: (old, new) pairs, each old text occurring exactly once in game_main.cpp."""
    if prefix is None:
        prefix = BUILD_COUNTER if probe == PROBE else ""
    if probe == PROBE:
        wraps = (*wraps, "vkGetDeviceProcAddr")
    main = Path(__file__).resolve().parents[1] / "src/game_main.cpp"
    source = main.read_text()
    if source.count(ANCHOR) != 1:
        raise RuntimeError("Review the game render loop before replaying Vulkan frames")
    if loading_probe:
        loading = "state.renderer.render_loading(draws);"
        if source.count(loading) != 1:
            raise RuntimeError("Review the loading presenter before injecting a stall")
        source = source.replace(loading, loading + loading_probe)
    for old, new in edits:
        if source.count(old) != 1:
            raise RuntimeError(f"Review game_main.cpp: probe edit anchor not unique: {old!r}")
        source = source.replace(old, new)
    if fixed_step:
        timer = "const double elapsed = "  # prefix: the right-hand side differs between versions
        if source.count(timer) != 1:
            raise RuntimeError("Review the game clock before replaying Vulkan frames")
        source = source.replace(timer, "const double elapsed = 1.0/30; [[maybe_unused]] const double wall_elapsed = ")
    driver = scratch / "probe.cpp"
    driver.write_text(prefix + source.replace(ANCHOR, probe + ANCHOR))
    commands = subprocess.check_output(["ninja", "-t", "commands", "pusu-game"], cwd=build, text=True)
    # Reuse the actual target's flags and libraries. Never write its object, depfile or executable.
    rows = [shlex.split(line) for line in commands.splitlines()]
    compile_args, = [row for row in rows if "-c" in row and str(main) in row]
    obj = compile_args[compile_args.index("-o") + 1]
    probe_obj = scratch / "probe.o"
    subprocess.run(compile_args[:compile_args.index("-MD")] + ["-c", driver, "-o", probe_obj],
                   cwd=build, check=True)
    link, = [row for row in rows if obj in row and "bin/pusu-game" in row]
    if link[:2] != [":", "&&"] or link[-2:] != ["&&", ":"]:
        raise RuntimeError("Unsupported Ninja link command")
    binary = scratch / "bin/probe"
    binary.parent.mkdir()
    (scratch / "lib").symlink_to(build / "lib", target_is_directory=True)
    link = [arg.replace(r"\$ORIGIN", "$ORIGIN") for arg in link[2:-2]
            if not arg.startswith("-Wl,--dependency-file=")]
    link[link.index(obj)] = probe_obj
    link[link.index("bin/pusu-game")] = binary
    link += [f"-Wl,--wrap={name}" for name in wraps]
    subprocess.run(link, cwd=build, check=True)
    return binary


def replay(binary, data, run, rays):
    # Only the image checks need Pillow; probe builders import this module without it.
    from PIL import Image, ImageChops
    run.mkdir()
    settings = run / "settings.ini"
    settings.write_text("renderer=vulkan\nwidth=1024\nheight=768\nvsync=0\nmsaa=0\n"
                        f"ray_tracing={int(rays)}\nray_ao=1\nray_gi=1\nray_contacts=1\nhdr_tonemapping=1\n"
                        "virtual_light_enabled=0\nray_shadows=0\nray_reflections=0\n")
    env = dict(os.environ, TMPDIR=str(run), XDG_DATA_HOME=str(run), XDG_CONFIG_HOME=str(run),
               XDG_CACHE_HOME=str(run), SDL_AUDIODRIVER="dummy", VK_LOADER_DEBUG="layer",
               VK_INSTANCE_LAYERS="VK_LAYER_KHRONOS_validation", VK_LAYER_VALIDATE_SYNC="1")
    log = run / "game.log"
    with log.open("w") as stream:
        subprocess.run([binary, "--data", data, "--chapter", "2", "--settings", settings],
                       env=env, stdout=stream, stderr=subprocess.STDOUT, check=True, timeout=300)
    text = log.read_text(errors="replace")
    if ('Inserted device layer "VK_LAYER_KHRONOS_validation"' not in text
            or any(error in text for error in ("Validation Error", "SYNC-HAZARD", "VUID-"))):
        raise RuntimeError(f"Missing or failed Vulkan validation in {log}")
    state = dict(line[3:].split(" ", 1) for line in text.splitlines() if line.startswith("AO "))
    if int(state["rays"]) != int(rays):
        raise RuntimeError(f"Unexpected ray tracing setting in {log}")
    paths = sorted(run.glob("pusu-chapter-*/pusu/screenshots/pusu-*.png"))
    images = [Image.open(path).convert("RGB") for path in paths]
    if len(images) != 62 or len({image.size for image in images}) != 1:
        raise RuntimeError(f"Capture count or dimensions changed in {run}")
    ground = images[8:24]
    if any(ImageChops.difference(ground[2], frame).getbbox() for frame in images[24:40]):
        raise RuntimeError(f"Unstable indirect diffuse across repeated fixed-pose frames in {run}")
    direct = images[40:52]
    bounce = images[52:]
    if any(ImageChops.difference(bounce[i], images[j]).getbbox() for i, j in ((0, 0), (1, 2), (3, 3))):
        raise RuntimeError(f"Second bounce bypass or first-bounce restoration failed in {run}")
    if ImageChops.difference(direct[0], images[0]).getbbox():
        raise RuntimeError(f"Original camera baseline did not restore in {run}")
    if any(ImageChops.difference(a, b).getbbox() for view in (images[:8], ground, direct, bounce)
           for a, b in zip(view[:len(view)//2], reversed(view))):
        raise RuntimeError(f"Unstable captures in {run}")
    base, ao, gi, both = images[:4]

    def measure(label, dark, bright, *, monotone=True):
        delta = ImageChops.difference(dark, bright)
        if bool(delta.getbbox()) != rays:
            raise RuntimeError(f"Unexpected {label} response in {run}")
        if monotone and ImageChops.subtract(dark, bright).getbbox():
            raise RuntimeError(f"Unexpected {label} brightness direction in {run}")
        r, g, blue = delta.split()
        return {"changed_pixels": sum(ImageChops.lighter(r, ImageChops.lighter(g, blue)).histogram()[1:]),
                "max_delta": max(hi for lo, hi in delta.getextrema())}

    return {"rays": rays, "gpu": state["device"], "tick": int(state["tick"]), "size": base.size,
            **measure("AO", ao, base), "gi": measure("GI", base, gi),
            "second_bounce": measure("Second bounce", gi, bounce[2]),
            "second_bounce_ao": measure("Second bounce with AO", both, bounce[4]),
            "ao_with_gi": measure("AO with GI", both, gi), "gi_with_ao": measure("GI with AO", ao, both),
            "contacts": [measure(f"Contacts with mask {i}", ground[4+i], ground[i]) for i in range(4)],
            "directional": [measure("Directional light", direct[i], direct[i+1]) for i in (0, 3)],
            "shadows": [measure("Shadow", direct[i+2], direct[i+1]) for i in (0, 3)],
            "reflections": [measure("Reflection", direct[i], direct[i+3], monotone=False) for i in range(3)],
            "frames": [str(path) for path in paths]}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("data", type=Path)
    parser.add_argument("output", type=Path, help="New evidence directory")
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(mode=0o700, parents=True)
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        probe = build_probe(args.build.resolve(), Path(tmp), fixed_step=True)
        results = [replay(probe, args.data.resolve(), out / name, rays)
                   for name, rays in (("ray-query", True), ("raster", False))]
    report = json.dumps(results, indent=2)
    (out / "report.json").write_text(report + "\n")
    print(report)

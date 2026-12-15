"""Read both Vulkan outputs during a controlled camera pan in retail Harabe."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile

from PIL import Image, ImageChops, ImageStat
from ray_ao import build_probe

PROBE = r"""
        static unsigned frames{};
        if (scene.level && scene.gameplay_frame && ++frames==120) {
            auto config=settings;
            config.fsr_upscale=config.fsr_frame_generation=true;
            config.render_scale=67;
            renderer.apply_settings(config);
            auto* vk=renderer.vulkan();
            std::array<pusu::InterfaceQuad,1> bar{};
            bar[0].rect={102,721,819,9};
            bar[0].shader="progress_bar";
            // Freeze UV at an opaque interior texel. The real bar has transparent edges.
            bar[0].uv={14.5f/819.f,0.5f,0,0};
            bar[0].full_viewport=true;
            materials.construct(bar[0].shader,0,0,false);
            int width{},height{};
            window.drawable_size(width,height);
            if(width!=config.width || height!=config.height)
                throw std::runtime_error("Unexpected FSR display extent");
            const auto pitch=std::size_t(width)*4;
            std::vector<std::uint8_t> pixels(pitch*height);
            auto save=[&](std::string name,bool generated) {
                // Settings recreate the scene target on the next frame acquisition.
                int input_width{},input_height{};
                vk->scene_size(input_width,input_height);
                if(input_width!=(width*67+50)/100 || input_height!=(height*67+50)/100)
                    throw std::runtime_error("Unexpected FSR render extent");
                if(config.ray_tracing && name=="midpoint") {
                    std::vector<float> guide(std::size_t(input_width)*input_height*4);
                    vk->readback_ao(guide);
                    std::size_t receivers{}, accumulated{}, diffuse{}, animated{};
                    // Decode the joint AO age and diffuse RGB packed by ray_query.glsl.
                    for(std::size_t i=0;i<guide.size();i+=4) {
                        for(auto j:{0,2,3}) {
                            float v=guide[i+j];
                            if(!(v>=0 && v<16777216 && v==std::floor(v)))
                                throw std::runtime_error("Invalid FSR ray guide");
                        }
                        if(!std::isfinite(guide[i+1]))throw std::runtime_error("Invalid FSR ray depth");
                        if(guide[i+3]==0)continue;
                        // material.frag negates depth for animated surfaces that cannot lend color.
                        animated+=guide[i+1]<0;
                        if(unsigned(guide[i+3])%65536==0 || guide[i+1]==0)
                            throw std::runtime_error("Invalid FSR ray receiver");
                        ++receivers;
                        auto age=(unsigned(guide[i])%65536)/2048;
                        if(age<1||age>24)throw std::runtime_error("Invalid FSR ray history age");
                        accumulated+=age>1;
                        diffuse+=std::max({guide[i],guide[i+2],guide[i+3]})>=65536;
                    }
                    std::cout<<"FSR ray guide "<<receivers<<" "<<accumulated<<" "<<diffuse<<" "<<animated<<"\n";
                }
                if(generated)vk->readback_generated(pixels,pitch);
                else vk->readback(pixels,pitch);
                auto path=std::filesystem::path(std::getenv("TMPDIR"))/(name+".rgba");
                auto* f=std::fopen(path.c_str(),"wb");
                if(!f)throw std::runtime_error("Cannot open replay image");
                const auto written=std::fwrite(pixels.data(),1,pixels.size(),f);
                if(std::fclose(f)||written!=pixels.size())throw std::runtime_error("Short image write");
            };
            const auto baseline=vk->frame_counts();
            auto last_start=std::chrono::steady_clock::now();
            unsigned sequence{};
            auto shot=[&](float shift,bool pair,std::string name={},bool hud=false,bool roll=false) {
                auto view=scene;
                auto& c=view.camera;
                c.position.x+=shift*c.view[0];
                c.position.y+=shift*c.view[4];
                c.position.z+=shift*c.view[8];
                for(int i=0;i<3;++i)c.frame0[12+i]+=shift*c.view[i*4];
                c.view[12]-=shift;
                if(roll) {
                    // Half-turn around the optical axis, keeping position and facing fixed.
                    for(int col=0;col<4;++col)for(int row=0;row<2;++row)
                        c.view[4*col+row]*=-1;
                    for(int col=0;col<2;++col)for(int row=0;row<3;++row)
                        c.frame0[4*col+row]*=-1;
                }
                const auto start=std::chrono::steady_clock::now();
                const auto interval=std::chrono::duration<double,std::milli>(start-last_start).count();
                last_start=start;
                ++sequence;
                auto before=vk->frame_counts();
                renderer.render(view,hud?std::span<const pusu::InterfaceQuad>(bar):std::span<const pusu::InterfaceQuad>{});
                if(!name.empty()){
                    save(name,false);
                    if(pair)save(name+"-generated",true);
                }
                if(!renderer.present())throw std::runtime_error("Presentation failed");
                auto after=vk->frame_counts();
                if(name=="first" && config.ray_tracing &&
                   (after.warmed_ray_pipelines<=before.warmed_ray_pipelines ||
                    after.lazy_ray_pipelines!=before.lazy_ray_pipelines))
                    throw std::runtime_error("First FSR view did not precompile all visible ray pipelines");
                std::cout<<"FSR shot "<<sequence<<" "<<name<<" interval_ms="<<interval
                    <<" starts="<<after.fsr_starts-before.fsr_starts
                    <<" discontinuities="<<after.fsr_discontinuities-before.fsr_discontinuities
                    <<" timeouts="<<after.fsr_timeouts-before.fsr_timeouts
                    <<" color="<<after.fsr_color_resets-before.fsr_color_resets
                    <<" generated="<<after.generated-before.generated<<"\n";
                const bool start_history=name=="first" || name=="resume" || name=="lighting" || name=="unfiltered";
                const bool color=name=="gamma";
                const bool timeout=name=="timeout";
                const bool discontinuity=!pair && !start_history && !timeout && !color;
                if(after.fsr_starts-before.fsr_starts!=start_history ||
                   after.fsr_discontinuities-before.fsr_discontinuities!=discontinuity ||
                   after.fsr_timeouts-before.fsr_timeouts!=timeout ||
                   after.fsr_color_resets-before.fsr_color_resets!=color)
                    throw std::runtime_error("Unexpected FSR reset reason at shot "+std::to_string(sequence)+" "+name);
                if(after.native!=before.native+1||after.generated!=before.generated+pair||
                    after.upscaled!=before.upscaled+1)
                    throw std::runtime_error("Unexpected presentation counts at shot "+std::to_string(sequence)+
                        " "+name+" (render start interval "+std::to_string(interval)+" ms, generated "+
                        std::to_string(after.generated-before.generated)+", expected "+std::to_string(pair)+")");
            };
            shot(0,false,"first");
            for(int i=1;i<=8;++i)shot(i*2,true,i==8?"previous":"");
            shot(18,true,"current",true);
            shot(80,false,"cut");
            renderer.render_loading(bar);
            if(!renderer.present())throw std::runtime_error("Loading present failed");
            shot(80,false,"resume");
            // Replay the same lead-in, rendering the true halfway camera this time.
            shot(0,false);
            for(int i=1;i<=8;++i)shot(i*2,true);
            shot(17,true,"midpoint");
            shot(17,false,"roll",false,true);
            shot(17,true,"",false,true);
            shot(17,false,"unroll");
            SDL_Delay(550);
            shot(17,false,"timeout");
            shot(17,true);
            // A brightness change must not interpolate from the old color response.
            config.gamma=2.f;
            renderer.apply_settings(config);
            shot(17,false,"gamma");
            config.master_volume=.5f;
            renderer.apply_settings(config);
            shot(17,true);
            if(config.ray_tracing) {
                config.ray_reflections=false;
                renderer.apply_settings(config);
                shot(17,false,"lighting");
                shot(17,true);
                config.ray_ao_filter=false;
                renderer.apply_settings(config);
                shot(17,false,"unfiltered");
                // Without the AO guide, changing the saved GI filter preference has no effect.
                config.ray_gi_filter=false;
                renderer.apply_settings(config);
                shot(17,true);
            }
            const auto end=vk->frame_counts();
            std::cout<<"FSR resets "<<end.fsr_starts-baseline.fsr_starts<<" "
                <<end.fsr_discontinuities-baseline.fsr_discontinuities<<" "
                <<end.fsr_timeouts-baseline.fsr_timeouts<<" "
                <<end.fsr_color_resets-baseline.fsr_color_resets<<"\n";
            break;
        }
"""


def compare(out, width, height):
    def read(name):
        data = (out / f"{name}.rgba").read_bytes()
        if len(data) != width * height * 4:
            raise RuntimeError(f"Unexpected {name} RGBA byte count {len(data)}")
        image = Image.frombytes("RGBA", (width, height), data).convert("RGB")
        if ImageStat.Stat(image).stddev[0] < 1:
            raise RuntimeError(f"Empty {name} frame")
        image.save(out / f"{name}.png")
        return image

    for name in ("first", "cut", "resume"):
        read(name)
    if ImageStat.Stat(read("gamma")).mean[0] <= ImageStat.Stat(read("timeout")).mean[0]:
        raise RuntimeError("Gamma change did not brighten the scene")
    previous, generated, current = map(read, ("previous", "current-generated", "current"))
    world = (0, 0, width, 700 * height // 768)
    # Keep the sample inside fully covered pixels at fractional viewport scales.
    hud = ((102 * width + 1023) // 1024, (721 * height + 767) // 768,
           921 * width // 1024, 730 * height // 768)
    midpoint = read("midpoint")

    def distance(a, b, box):
        return sum(ImageStat.Stat(ImageChops.difference(a, b).crop(box)).mean) / 3

    rolled, restored = read("roll"), read("unroll")
    if distance(rolled.transpose(Image.Transpose.ROTATE_180), restored, world) >= distance(rolled, restored, world):
        raise RuntimeError("Roll probe did not reverse screen orientation")

    a, b, full = (distance(previous, generated, world), distance(current, generated, world),
                  distance(previous, current, world))
    if not 0 < max(a, b) < full or min(a, b) == 0:
        raise RuntimeError(f"Expected intermediate motion, got mean RGB differences {a}, {b} vs {full}")
    if distance(previous, current, hud) <= 1 or distance(current, generated, hud) != 0:
        raise RuntimeError("Missing or interpolated progress bar")
    errors = [distance(image, midpoint, world) for image in (previous, generated, current)]
    # A cross-fade can beat both endpoints without reconstructing motion.
    blend_error = distance(Image.blend(previous, current, 0.5), midpoint, world)
    if not errors[1] < min(errors[0], errors[2], blend_error):
        raise RuntimeError(f"Generated frame failed to improve midpoint error {errors} vs blend {blend_error}")
    return dict(output=[width, height], internal=[(n * 67 + 50) // 100 for n in (width, height)],
                midpoint_errors=errors, blend_error=blend_error, previous_to_generated=a,
                generated_to_current=b, previous_to_current=full,
                hud_difference=distance(current, generated, hud))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("build", "data", "output"):
        parser.add_argument(key, type=Path)
    parser.add_argument("--sdr", action="store_true")
    parser.add_argument("--vsync", action="store_true")
    parser.add_argument("--rt", action="store_true", help="Enable ray queries and filtered two-bounce GI")
    parser.add_argument("--uhd", action="store_true", help="Require a 3840x2160 drawable")
    args = parser.parse_args()
    width, height = (3840, 2160) if args.uhd else (1024, 768)
    out = args.output.resolve()
    out.mkdir(mode=0o700, parents=True)
    settings = out / "settings.ini"
    rays = "".join(f"{key}={int(args.rt)}\n" for key in (
        "ray_tracing", "ray_ao", "ray_gi", "ray_contacts", "ray_gi_second_bounce",
        "ray_gi_filter", "ray_area_lights", "ray_ao_filter"))
    settings.write_text(f"renderer=vulkan\nwidth={width}\nheight={height}\nvsync={int(args.vsync)}\nmsaa=0\n"
                        f"{rays}bloom=0\nhdr_tonemapping={int(not args.sdr)}\n")
    env = dict(os.environ, TMPDIR=str(out), HOME=str(out), XDG_DATA_HOME=str(out), XDG_CONFIG_HOME=str(out),
               XDG_CACHE_HOME=str(out), SDL_AUDIODRIVER="dummy", VK_LOADER_DEBUG="layer",
               VK_INSTANCE_LAYERS="VK_LAYER_KHRONOS_validation", VK_LAYER_VALIDATE_SYNC="1")
    log = out / "game.log"
    with tempfile.TemporaryDirectory(dir=out) as tmp, log.open("w") as stream:
        binary = build_probe(args.build.resolve(), Path(tmp), PROBE, fixed_step=True)
        subprocess.run([binary, "--data", args.data.resolve(), "--chapter", "2", "--settings", settings],
                       env=env, stdout=stream, stderr=subprocess.STDOUT, check=True, timeout=300)
    text = log.read_text(errors="replace")
    if ('Inserted device layer "VK_LAYER_KHRONOS_validation"' not in text
            or any(error in text for error in ("Validation Error", "SYNC-HAZARD", "VUID-"))):
        raise RuntimeError(f"Missing or failed Vulkan validation in {log}")
    result = compare(out, width, height)
    resets, = (s for s in text.splitlines() if s.startswith("FSR resets "))
    starts, discontinuities, timeouts, color = map(int, resets.split()[2:])
    # First, resume, optional reflection and AO changes, two translations and two rolls, one long wall interval, gamma.
    if (starts, discontinuities, timeouts, color) != (2 + 2 * int(args.rt), 4, 1, 1):
        raise RuntimeError(f"Unexpected FSR history reset counts: {resets}")
    result["history"] = dict(starts=starts, discontinuities=discontinuities, timeouts=timeouts, color=color)
    if args.rt:
        line, = (s for s in text.splitlines() if s.startswith("FSR ray guide "))
        receivers, accumulated, diffuse, animated = map(int, line.split()[3:])
        if min(receivers, accumulated, diffuse) <= 0:
            raise RuntimeError(f"Missing ray receivers, history or indirect lighting: {line}")
        result["ray_guide"] = dict(receivers=receivers, accumulated=accumulated, diffuse=diffuse,
                                   animated=animated)
    (out / "report.json").write_text(json.dumps(result, indent=2) + "\n")

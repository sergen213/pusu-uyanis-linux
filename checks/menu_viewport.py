"""Compare the retail main menu on OpenGL and Vulkan using an isolated, unscaled display."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from PIL import Image, ImageChops, ImageStat
from ray_ao import build_probe


ODD = (1281, 721)
# Same 540x405 authored area across these shapes, including asymmetric margins.
SHAPES = ((540, 405), (540, 432), (648, 405), (720, 405), (945, 405), (1440, 405),
          (540, 540), (540, 960))
MATRIX = (*SHAPES, (320, 200), ODD)


PROBE = r"""
        struct MenuCase { int width,height,left,top,right,bottom; const char* file; };
        static constexpr MenuCase cases[]={@CASES@};
        static unsigned shown{},index{};
        if(game.menu_visible() && ++shown==20) {
            const auto& c=cases[index];
            std::cerr<<"Menu capture "<<c.file<<'\n';
            int w{},h{};
            SDL_GetWindowSize(window.get(),&w,&h);
            if(w!=c.width || h!=c.height || drawable_width!=w || drawable_height!=h)
                throw std::runtime_error("Menu regression requires exact window and drawable dimensions");
            if(@ENHANCED@) {
                const auto root=std::filesystem::canonical("/proc/self/exe").parent_path().parent_path();
                if(!settings.enhanced_ui || assets.path("font/fonts.lst").parent_path().parent_path()!=root/"share/pusu/enhanced-ui")
                    throw std::runtime_error("Enhanced UI did not load from the staged pack");
            }
            renderer.render(scene,interface.draw_data());
            auto path=screenshot(window,renderer.vulkan());
            if(!renderer.present())throw std::runtime_error("Menu presentation failed");
            std::filesystem::rename(path,std::filesystem::path(std::getenv("XDG_DATA_HOME"))/c.file);

            // Capture the original menu action without starting a campaign.
            static std::string action;
            interface.set_action_handler([](const pusu::MenuAction& a){action=a.name;});
            const auto release=[&](int x,int y) {
                SDL_Event click{};
                click.type=SDL_MOUSEBUTTONUP;
                click.button.button=SDL_BUTTON_LEFT;
                click.button.x=x;
                click.button.y=y;
                const auto mouse=menu_mouse(window,click);
                action.clear();
                interface.input(click,mouse.point,mouse.outside,mouse.off_screen);
                const bool outside=x<c.left || x>=c.right || y<c.top || y>=c.bottom;
                // The Enhanced UI canvas uses the margins; the 4:3 box leaves them dead.
                if(mouse.outside!=outside || (outside && !@CANVAS@ && !action.empty()))
                    throw std::runtime_error("Menu margin mismatch at "+std::to_string(x)+","+std::to_string(y));
                return action=="yeni_oyun";
            };
            const auto point=[&](int x,int y){SDL_Event motion{};motion.type=SDL_MOUSEMOTION;motion.motion.x=x;motion.motion.y=y;return menu_mouse(window,motion);};
            // The canvas keeps the left column's distance to the window's left edge.
            const int left=@CANVAS@?0:c.left;
            const int x=left+90*(c.right-c.left)/1024, y=c.top+400*(c.bottom-c.top)/768;
            if(!release(x,y))throw std::runtime_error("New Game missed inside its control");
            if(c.left>0)release(c.left-1,y);
            if(c.right<w)release(c.right,y);
            if(c.top>0)release(x,c.top-1);
            if(c.bottom<h)release(x,c.bottom);
            if(point(c.left,c.top).outside || point(c.right-1,c.bottom-1).outside)
                throw std::runtime_error("Menu safe area clipped");
            if(w==1281 && h==721)
                for(int row=361;row<=400;++row)
                    if(release(left+84,row)!=(row>=362 && row<=399))
                        throw std::runtime_error("Unexpected New Game hit at row "+std::to_string(row));

            if(++index==std::size(cases))break;
            // Reuse the loaded game and let the normal event/render loop settle after resize.
            settings.width=cases[index].width;
            settings.height=cases[index].height;
            window.apply(settings);
            shown=16;
            continue;
        }
"""


def safe_area(width, height):
    # The extra pixel belongs on the right or top (OpenGL's lower-left origin).
    w = min(width, height * 4 // 3)
    h = w * 3 // 4
    left, top = (width - w) // 2, (height - h + 1) // 2
    return left, top, left + w, top + h


def alignment(reference, sample, dx, dy, label):
    w, h = reference.size
    interior = reference.crop((4, 4, w - 4, h - 4))
    errors = []
    for step in (-1, 0, 1):
        x, y = step * dx, step * dy
        shifted = sample.crop((4 + x, 4 + y, w - 4 + x, h - 4 + y))
        errors.append(sum(ImageStat.Stat(ImageChops.difference(interior, shifted)).mean) / 3)
    if errors[1] >= min(errors[0], errors[2]):
        raise RuntimeError(f"{label} misaligned or indistinguishable: {errors}")
    return errors


def check(args):
    out = args.output.resolve()
    out.mkdir(mode=0o700, parents=True)
    sizes = MATRIX if args.matrix else (ODD,)
    files = {size: "%dx%d.png" % size if args.matrix else "menu.png" for size in sizes}
    cases = ",".join('{%d,%d,%d,%d,%d,%d,"%s"}' % (*size, *safe_area(*size), name)
                     for size, name in files.items())
    enhanced = args.enhanced_ui is not None
    # The pack's menu panorama lays the menu out on the whole window (docs/IN_GAME_SETTINGS.md).
    canvas = enhanced and (args.enhanced_ui / "textures/3te_panorama/menu_background.jpg").is_file()
    probe = PROBE.replace("@CASES@", cases).replace("@ENHANCED@", str(enhanced).lower()).replace("@CANVAS@", str(canvas).lower())
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        # AssetStore rejects symlinked pack roots. Stage once beside bin/probe.
        if enhanced:
            shutil.copytree(args.enhanced_ui, Path(tmp) / "share/pusu/enhanced-ui", symlinks=True)
        binary = build_probe(args.build.resolve(), Path(tmp), probe, fixed_step=True)
        width, height = sizes[0]
        for mode in ("opengl", "vulkan"):
            root = out / mode
            root.mkdir()
            settings = root / "settings.ini"
            settings.write_text(f"renderer={mode}\nwidth={width}\nheight={height}\nvsync=0\nmsaa=0\n"
                                f"bloom=0\nhdr_tonemapping=0\nray_tracing=0\nenhanced_ui={int(enhanced)}\n")
            env = dict(os.environ, HOME=str(root), XDG_CONFIG_HOME=str(root), XDG_DATA_HOME=str(root),
                       XDG_CACHE_HOME=str(root), SDL_AUDIODRIVER="dummy")
            with (root / "game.log").open("w") as log:
                subprocess.run([binary, "--data", args.data.resolve(), "--settings", settings],
                               env=env, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=60)
    report = {}
    baseline = {}
    for size, name in files.items():
        area = safe_area(*size)
        images = []
        for mode in ("opengl", "vulkan"):
            with Image.open(out / mode / name) as image:
                if image.size != size:
                    raise RuntimeError(f"Unexpected {mode} {name} menu size {image.size}")
                rgb = image.convert("RGB")
            if args.matrix:
                # The retail background spans the safe width, with black within the art above/below.
                bounds = rgb.getbbox()
                if enhanced and (args.enhanced_ui / "textures/3te_panorama/menu_background.jpg").is_file():
                    if bounds != (0, 0, *size):
                        raise RuntimeError(f"{mode} {name}: panorama does not cover the viewport: {bounds}")
                elif not bounds or bounds[::2] != area[::2] or bounds[1] < area[1] or bounds[3] > area[3]:
                    raise RuntimeError(f"{mode} {name}: menu bounds {bounds} outside safe area {area}")
            crop = rgb.crop(area)
            images.append(crop)
            if size == SHAPES[0]:
                baseline[mode] = crop
            elif size in SHAPES and not canvas:  # The canvas moves pieces with the window's shape.
                alignment(baseline[mode], crop, 0, 1, f"{mode} {name} vs 4:3 rows")
                alignment(baseline[mode], crop, 1, 0, f"{mode} {name} vs 4:3 columns")
        gl, vk = images
        result = dict(row_offset_rgb_errors=alignment(gl, vk, 0, 1, f"{name} rows"))
        if args.matrix:
            result.update(safe_area=area, column_offset_rgb_errors=alignment(gl, vk, 1, 0, f"{name} columns"))
            report[name] = result
        else:
            report = result
    (out / "report.json").write_text(json.dumps(report) + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("build", "data", "output"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--matrix", action="store_true", help="exercise ten window shapes on both APIs")
    parser.add_argument("--enhanced-ui", type=Path, metavar="DIR", help="stage and require a local Enhanced UI pack")
    check(parser.parse_args())

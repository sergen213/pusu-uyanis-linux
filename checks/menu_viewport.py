"""Compare an odd-height retail main menu on OpenGL and Vulkan using an isolated display."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile

from PIL import Image, ImageChops, ImageStat
from ray_ao import build_probe


PROBE = r"""
        static unsigned shown{};
        if(game.menu_visible() && ++shown==20) {
            int w{},h{};
            SDL_GetWindowSize(window.get(),&w,&h);
            if(w!=1281 || h!=721 || drawable_width!=w || drawable_height!=h)
                throw std::runtime_error("Menu regression requires an exact 1281x721 window and drawable");
            renderer.render(scene,interface.draw_data());
            auto path=screenshot(window,renderer.vulkan());
            if(!renderer.present())throw std::runtime_error("Menu presentation failed");
            std::filesystem::rename(path,std::filesystem::path(std::getenv("XDG_DATA_HOME"))/"menu.png");

            // Capture the original menu action without starting a campaign.
            std::string action;
            interface.set_action_handler([&](const pusu::MenuAction& a){action=a.name;});
            SDL_Event event{};
            event.type=SDL_MOUSEBUTTONUP;
            event.button.button=SDL_BUTTON_LEFT;
            event.button.x=244;
            for(int y=361;y<=400;++y) {
                event.button.y=y;
                const auto mouse=menu_mouse(window,event.button.x,event.button.y);
                action.clear();
                interface.input(event,mouse.point,mouse.outside);
                if((action=="yeni_oyun")!=(y>=362 && y<=399))
                    throw std::runtime_error("Unexpected New Game hit at row "+std::to_string(y));
            }
            break;
        }
"""


def check(args):
    out = args.output.resolve()
    out.mkdir(mode=0o700, parents=True)
    images = []
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        binary = build_probe(args.build.resolve(), Path(tmp), PROBE, fixed_step=True)
        for mode in ("opengl", "vulkan"):
            root = out / mode
            root.mkdir()
            settings = root / "settings.ini"
            settings.write_text(f"renderer={mode}\nwidth=1281\nheight=721\nvsync=0\nmsaa=0\n"
                                "bloom=0\nhdr_tonemapping=0\nray_tracing=0\n")
            env = dict(os.environ, HOME=str(root), XDG_CONFIG_HOME=str(root), XDG_DATA_HOME=str(root),
                       XDG_CACHE_HOME=str(root), SDL_AUDIODRIVER="dummy")
            with (root / "game.log").open("w") as log:
                subprocess.run([binary, "--data", args.data.resolve(), "--settings", settings],
                               env=env, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=60)
            with Image.open(root / "menu.png") as image:
                if image.size != (1281, 721):
                    raise RuntimeError(f"Unexpected {mode} menu size {image.size}")
                images.append(image.convert("RGB"))
    gl, vk = images
    # Compare the same interior region against both one-row shifts.
    reference = gl.crop((164, 5, 1117, 717))
    errors = []
    for dy in (-1, 0, 1):
        sample = vk.crop((164, 5 + dy, 1117, 717 + dy))
        errors.append(sum(ImageStat.Stat(ImageChops.difference(reference, sample)).mean) / 3)
    if errors[1] >= min(errors[0], errors[2]):
        raise RuntimeError(f"Menu rows misaligned or indistinguishable: {errors}")
    (out / "report.json").write_text(json.dumps(dict(row_offset_rgb_errors=errors)) + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("build", "data", "output"):
        parser.add_argument(name, type=Path)
    check(parser.parse_args())

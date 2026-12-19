#!/usr/bin/env python3
"""Real-pointer menu checks inside a private KWin (run it through checks/private_kwin.sh).

A real compositor pointer (checks/fake_pointer.c, KWin's fake-input protocol) moves, clicks and types
in the running game, and the game's own frames (live-script "shot" every few frames) are the evidence.

  KWIN_SOCKET=pusu-x checks/private_kwin.sh 3840 2160 1.4 python3 checks/menu_pointer.py \
      --game build/bin/pusu-game --data ASSET_ROOT --settings base.ini --scale 1.4 \
      --plan walk OUT width=3840 height=2160 fullscreen=1

Plans: walk (every menu element: original page lists and labels, left column, GELİŞMİŞ tabs, rows,
keep prompt, YENİ SÜRÜM; tab results in result.json), walkA/walkB (its two halves), keys (keyboard
walk), pad (gamepad walk through an SDL virtual gamepad, live script "pad"; sets gamepad=1),
pages (every menu page with the pointer parked at --park), hud (two gameplay frames).
The pointer mapping is measured from the game's drawn cursor (pixels per logical point in
result.json, 1.4 at desktop scale 1.4). key=value arguments override --settings.
"""
import argparse, json, os, subprocess, tempfile, time
from pathlib import Path
import numpy as np
from PIL import Image

START, EVERY = 240, 12
TAB_X = [(355, 58), (435, 58), (515, 82), (619, 46), (687, 64), (773, 52)]  # x, width
TABS = ["gs_hazir", "gs_ekran", "gs_goruntu", "gs_isik", "gs_gunes", "gs_oyun"]
PAGES = ["ana_sayfa", "ayarlar_goruntu", "ayarlar_ses", "ayarlar_kontroller", "gs_hazir", "gs_ekran", "gs_goruntu",
         "gs_isik", "gs_gunes", "gs_oyun", "gs_surum", "gs_onay", "gs_kur_onay", "cikis_onay", "yeni_oyun_onay",
         "oyun_yukle", "emegi_gecenler"]
KEY_PAGEDOWN, KEY_PAGEUP, KEY_ESC = 109, 104, 1
TAB_X = [(355, 58), (435, 58), (515, 82), (619, 46), (687, 64), (773, 52)]  # x, width
TABS = ["gs_hazir", "gs_ekran", "gs_goruntu", "gs_isik", "gs_gunes", "gs_oyun"]

# (kind, label, design x, design y). kind: click | hover | key:<code>
PLAN = [
    # hoverfrac: fractions of the drawable (cursor at the screen edges).
    ("hoverfrac", "edge_left", 0.01, 0.5), ("hoverfrac", "edge_right", 0.985, 0.5),
    ("hover", "orig_list_ekran_boyutu_right", 900, 234),
    ("hover", "orig_item_parlaklik_label", 400, 259),
    ("click", "orig_list_kan_right", 900, 284),
    ("click", "orig_list_kan_left", 770, 284),
    ("click", "nav_SES", 100, 405),
    ("click", "nav_KONTROLLER", 120, 455),
    ("click", "nav_GORUNTU", 110, 355),
    ("click", "nav_GELISMIS", 110, 505),
    ("click", "tab_Ekran", 464, 198), ("click", "tab_Goruntu", 556, 198), ("click", "tab_Isik", 642, 198),
    ("click", "tab_Gunes", 719, 198), ("click", "tab_Oyun", 799, 198), ("click", "tab_Hazir", 384, 198),
    ("click", "tab_Ekran_lower_edge", 464, 205),
    ("key:%d" % KEY_PAGEDOWN, "key_PageDown_to_Goruntu", 0, 0),
    ("key:%d" % KEY_PAGEUP, "key_PageUp_back_to_Ekran", 0, 0),
    ("hover", "tab_Goruntu_hover_on_Ekran", 556, 198),
    ("click", "aci_right_arrow", 900, 389),
    ("click", "aci_left_arrow", 770, 389),
    ("click", "aci_value_right_half", 860, 389),
    ("click", "aci_value_left_half", 810, 389),
    ("hover", "aci_label", 420, 389),
    ("click", "pencere_right_arrow", 900, 314),
    ("click", "onay_HAYIR", 680, 425),
    ("click", "pencere_right_arrow_again", 900, 314),
    ("click", "onay_EVET", 580, 425),
    ("click", "pencere_left_arrow", 770, 314),
    ("click", "onay_EVET_back", 580, 425),
    ("key:%d" % KEY_PAGEUP, "key_PageUp_to_Hazir", 0, 0),
    ("hover", "hazir_orijinal_row", 450, 264),
    ("hover", "hazir_gelismis_row", 450, 289),
    ("click", "nav_YENI_SURUM", 130, 555),
    ("click", "surum_DENETLE", 430, 560),
    ("hover", "surum_INDIR", 570, 560),
    ("hover", "surum_KUR", 720, 560),
    ("click", "nav_GELISMIS_from_surum", 110, 505),
    ("click", "nav_ANA_MENU", 120, 605),
]

# Keyboard walk (plan keys), starting on gs_ekran: focus moves along the tabs, Enter opens one,
# Page Down switches tab, Down walks the rows, Right/Left step a value, Escape leaves.
K_DOWN, K_RIGHT, K_LEFT, K_ENTER = 108, 106, 105, 28
KEYS = [("hoverfrac", "pointer_parked_right_edge", 0.985, 0.5)] + \
    [("key:%d" % K_DOWN, f"down{i}", 0, 0) for i in range(3)] + [("key:%d" % K_ENTER, "enter_focused_tab", 0, 0),
     ("key:%d" % KEY_PAGEDOWN, "pagedown", 0, 0)] + [("key:%d" % K_DOWN, f"row_down{i}", 0, 0) for i in range(8)] + \
    [("key:%d" % K_RIGHT, "right", 0, 0), ("key:%d" % K_LEFT, "left", 0, 0), ("key:%d" % KEY_ESC, "escape", 0, 0)]
# 4K walks run as two halves (each fits the 3-minute cap): A up to the tabs, B from gs_ekran on.
SPLIT = next(i for i, p in enumerate(PLAN) if p[1] == "key_PageDown_to_Goruntu")
PLANS = {"walk": PLAN, "keys": KEYS, "walkA": PLAN[:SPLIT], "walkB": PLAN[SPLIT:]}


def log_gpu(args, state, what):
    """Start/end lines for a shared GPU run log (--gpu-log), synced so a hard freeze keeps them."""
    if not args.gpu_log: return
    with open(args.gpu_log, "a") as f:
        f.write(f"{time.strftime('%Y-%m-%dT%H:%M:%S%z')} {args.agent} {state} {what}\n")
        f.flush(); os.fsync(f.fileno())


def build_pointer(directory):
    """checks/fake_pointer.c against the installed fake-input protocol."""
    xml = "/usr/share/plasma-wayland-protocols/fake-input.xml"
    source = Path(__file__).with_name("fake_pointer.c")
    for kind, name in (("client-header", "fake-input-client.h"), ("private-code", "fake-input.c")):
        subprocess.run(["wayland-scanner", kind, xml, str(directory / name)], check=True)
    flags = subprocess.run(["pkg-config", "--cflags", "--libs", "wayland-client"], check=True, capture_output=True, text=True).stdout.split()
    binary = directory / "fake_pointer"
    subprocess.run(["cc", "-O1", "-o", str(binary), str(source), str(directory / "fake-input.c"), f"-I{directory}", *flags], check=True)
    return binary


def start_game(args, out, settings, script):
    (out / "settings.ini").write_text("".join(f"{k}={v}\n" for k, v in settings.items()))
    (out / "script.txt").write_text("\n".join(script) + "\n")
    return subprocess.Popen([args.game, "--data", args.data, "--chapter", "2", "--settings", str(out / "settings.ini"),
                             "--live-script", str(out / "script.txt")],
                            env=dict(os.environ, TMPDIR=str(out)), stdout=(out / "game.log").open("w"), stderr=subprocess.STDOUT)


def pages(args, out, settings, pointer, what):
    """Every menu page (or plan hud: two gameplay frames; plan pad: the gamepad walk) with the pointer
    parked at --park."""
    hud = args.plan in ("hud", "pad")
    expected = ["hud1", "hud2"]
    if args.plan == "pad":
        # Shoulders switch tabs, the d-pad walks the focus over the tabs and rows, right on Pencere kipi
        # opens the keep prompt, B answers No, B again goes back. A first release attaches the pad.
        seq = ["rightshoulder", "rightshoulder", "leftshoulder"] + ["dpdown"] * 9 + ["dpright", "b", "b"]
        script = ["300 menu gs_hazir", "305 pad back up", "320 shot p00_start"]
        frame = 360
        for i, b in enumerate(seq, 1):
            script += [f"{frame} pad {b} down", f"{frame + 4} pad {b} up", f"{frame + 20} shot p{i:02d}_{b}"]
            frame += 40
        script.append(f"{frame} quit")
        expected = [line.split()[-1] for line in script if " shot " in line]
    elif hud:
        script = ["300 shot hud1", "420 shot hud2", "430 quit"]
    else:
        # The pointer moves once a menu is up: during play SDL holds it in relative mode.
        script = ["300 menu ana_sayfa", "310 shot warmup"]
        frame = 450
        for p in PAGES:
            script += [f"{frame} menu {p}", f"{frame + 20} shot {p}"]
            frame += 30
        script.append(f"{frame + 5} quit")
    game = start_game(args, out, settings, script)
    try:
        if not hud:
            deadline = time.time() + 120
            while not (out / "warmup.png").exists():
                if game.poll() is not None or time.time() > deadline: raise RuntimeError("game did not show the menu")
                time.sleep(0.1)
            ptr = subprocess.Popen([str(pointer)], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, text=True)
            lw, lh = args.width / args.scale, args.height / args.scale
            # Two moves: a pointer already at the target sends no motion.
            ptr.stdin.write(f"move {lw * .5:.2f} {lh * .5:.2f}\nsleep 200\nmove {lw * args.park[0]:.2f} {lh * args.park[1]:.2f}\nsleep 200\n")
            ptr.stdin.close()
        game.wait(150)
    finally:
        if game.poll() is None: game.kill()
    missing = [p for p in (expected if hud else PAGES) if not (out / f"{p}.png").exists()]
    if missing: raise SystemExit(f"{out}: missing {missing}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--game", required=True)
    parser.add_argument("--data", required=True)
    parser.add_argument("--settings", type=Path, help="base settings.ini (key=value arguments override it)")
    parser.add_argument("--plan", default="walk", choices=[*PLANS, "pages", "hud", "pad"])
    parser.add_argument("--width", type=int, required=True, help="private KWin output width in pixels")
    parser.add_argument("--height", type=int, required=True)
    parser.add_argument("--scale", type=float, default=1.0, help="its desktop scale")
    parser.add_argument("--park", type=float, nargs=2, default=(.985, .5), help="pages: pointer position, drawable fractions")
    parser.add_argument("--gpu-log", help="append start/end lines here")
    parser.add_argument("--agent", default="menu_pointer")
    parser.add_argument("out", type=Path)
    parser.add_argument("overrides", nargs="*")
    args = parser.parse_args()
    out = args.out.resolve(); out.mkdir(parents=True, exist_ok=True)
    kw_w, kw_h, kw_s = args.width, args.height, args.scale
    settings = {}
    if args.settings:
        for line in args.settings.read_text().splitlines():
            if "=" in line: k, v = line.split("=", 1); settings[k] = v
    settings.update(dict(a.split("=", 1) for a in args.overrides))
    for key, value in (("width", "1920"), ("height", "1080"), ("fullscreen", "1"), ("renderer", "vulkan"), ("ray_tracing", "0")):
        settings.setdefault(key, value)
    what = f"menu_pointer {args.plan} {out.name} out {kw_w}x{kw_h}@{kw_s} win {settings['width']}x{settings['height']} fs={settings['fullscreen']} {settings['renderer']} rt={settings['ray_tracing']} ui={settings.get('enhanced_ui', '0')}"
    pointer = build_pointer(Path(tempfile.mkdtemp(dir=out)))
    log_gpu(args, "start", what)
    if args.plan == "pad": settings["gamepad"] = "1"
    if args.plan in ("pages", "hud", "pad"):
        try: pages(args, out, settings, pointer, what)
        finally: log_gpu(args, "end", what)
        return
    PLAN = PLANS[args.plan]
    start_page = "gs_ekran" if args.plan in ("keys", "walkB") else "ayarlar_goruntu"
    game = start_game(args, out, settings, [f"{START - 20} menu {start_page}"] + [f"{START + i * EVERY} shot s{i:05d}" for i in range(4000)])
    ptr = subprocess.Popen([str(pointer)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    result = {"what": what, "steps": []}
    shot = [0]

    def send(cmd):
        ptr.stdin.write(cmd + "\n"); ptr.stdin.flush()
        if not ptr.stdout.readline().startswith("ok"): raise RuntimeError("fake pointer failed")

    def settle(n=3):
        """Path of a shot rendered at least n shots after now (complete: its successor exists)."""
        target = shot[0] + n
        deadline = time.time() + 120
        while not (out / f"s{target + 1:05d}.png").exists():
            if game.poll() is not None: raise RuntimeError(f"game exited rc {game.returncode}")
            if time.time() > deadline: raise RuntimeError("no shots")
            time.sleep(0.05)
        for i in range(shot[0], target):
            (out / f"s{i:05d}.png").unlink(missing_ok=True)
        shot[0] = target
        return out / f"s{target:05d}.png"

    def keep(path, name):
        final = out / name; os.replace(path, final); return final

    def img(p): return np.asarray(Image.open(p).convert("RGB"), dtype=np.int16)

    try:
        # Wait for the first shot (game up, menu shown).
        settle(0); settle(4)
        first = img(out / f"s{shot[0]:05d}.png")
        dh, dw = first.shape[:2]
        uw = min(dw, dh * 4 // 3); uh = max(1, uw * 3 // 4)
        left, top = (dw - uw) // 2, dh - uh - (dh - uh) // 2

        # Enhanced UI canvas (docs/IN_GAME_SETTINGS.md): x < 330 keeps its distance to the left edge,
        # the panel column and right of it to the right edge. Original UI: the centred 4:3 box.
        canvas = settings.get("enhanced_ui") == "1"

        def px(dx, dy):
            shift = 0 if not canvas else (-left if dx < 330 else dw - uw - left)
            return left + shift + dx * uw / 1024, top + dy * uh / 768

        # Calibration: two pointer positions on empty background inside the 4:3 area.
        lw, lh = kw_w / kw_s, kw_h / kw_s  # output pixels / fractional scale = compositor logical size
        # Guess only; the cursor calibration below measures the real mapping. A windowed SDL window
        # is centred with a ~19-point title bar; one drawable pixel is 1/kw_s logical point.
        ox, oy = (0, 0) if settings["fullscreen"] == "1" else ((lw - dw / kw_s) / 2, (lh - dh / kw_s) / 2 + 19)
        pts = [(ox + x / kw_s, oy + y / kw_s) for x, y in (px(150, 520), px(260, 600))]
        shots = []
        for i, p in enumerate(pts):
            send(f"move {p[0]:.2f} {p[1]:.2f}"); shots.append(img(keep(settle(), f"calib{i}.png")))
        a, b = shots
        red = lambda x: (x[..., 0] > 110) & (x[..., 1] < 90) & (x[..., 2] < 90)
        changed = np.abs(a - b).sum(-1) > 60
        tips = []
        for x, y in ((a, b), (b, a)):
            ys, xs = np.nonzero(changed & red(x) & ~red(y))
            if len(xs) < 20: raise RuntimeError("cursor not found in calibration shots")
            tips.append((float(np.percentile(xs, 0.5)), float(np.percentile(ys, 0.5))))
        sx = (tips[1][0] - tips[0][0]) / (pts[1][0] - pts[0][0]); bx = tips[0][0] - sx * pts[0][0]
        sy = (tips[1][1] - tips[0][1]) / (pts[1][1] - pts[0][1]); by = tips[0][1] - sy * pts[0][1]
        result.update(drawable=[dw, dh], ui_viewport=[left, top, uw, uh], pixels_per_point=[sx, sy], offset_px=[bx, by],
                      calibration=[{"logical": p, "cursor_px": t} for p, t in zip(pts, tips)])
        print(f"drawable {dw}x{dh} pixels/point {sx:.3f},{sy:.3f} offset {bx:.1f},{by:.1f}", flush=True)

        def logical(dx, dy):
            x, y = px(dx, dy); return (x - bx) / sx, (y - by) / sy

        def active_tab(image):
            vals = []
            for x, w in TAB_X:
                x0, y0 = px(x, 190); x1, y1 = px(x + w, 206)
                r = image[int(y0):int(y1), int(x0):int(x1)]
                vals.append(float((r.min(-1) > 200).mean()))
            return TABS[int(np.argmax(vals))] if max(vals) > 0.02 else None, vals

        # Display-mode changes move a window; windowed runs leave them to the fullscreen runs.
        plan = [p for p in PLAN if settings["fullscreen"] == "1" or not ("pencere" in p[1] or "onay" in p[1])]
        for n, (kind, label, dx, dy) in enumerate(plan):
            step = {"label": label, "kind": kind, "design": [dx, dy]}
            if kind.startswith("key:"):
                send(f"key {kind[4:]}")
            else:
                if kind == "hoverfrac":
                    lx, ly = (dx * dw - bx) / sx, (dy * dh - by) / sy
                else:
                    lx, ly = logical(dx, dy)
                step["logical"] = [lx, ly]
                if not (0 <= lx < lw and 0 <= ly < lh):
                    step["unreachable"] = True; print(json.dumps(step), flush=True); result["steps"].append(step); continue
                send(f"move {lx:.2f} {ly:.2f}")
                h = keep(settle(), f"{n:02d}-{label}-hover.png"); step["hover"] = h.name
                step["tab_hover"] = active_tab(img(h))[0]
                if kind == "click":
                    send("click"); settle(2)
                    # Off the element, so a hover highlight cannot pass for the new page.
                    send(f"move {pts[0][0]:.2f} {pts[0][1]:.2f}")
            if not kind.startswith("hover"):
                f = keep(settle(5 if "pencere" in label or "onay" in label else 3), f"{n:02d}-{label}-after.png")
                step["after"] = f.name; step["tab_after"] = active_tab(img(f))[0]
            print(json.dumps(step), flush=True)
            result["steps"].append(step)
    finally:
        (out / "result.json").write_text(json.dumps(result, indent=1))
        game.terminate()
        try: game.wait(20)
        except subprocess.TimeoutExpired: game.kill()
        ptr.stdin.close(); ptr.wait(5)
        log_gpu(args, "end", what)
        for p in out.glob("s0*.png"): p.unlink()


if __name__ == "__main__":
    main()

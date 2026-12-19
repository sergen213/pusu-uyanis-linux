#!/usr/bin/env python3
"""Gameplay flicker check: while playing below the adaptive-sync floor, presentations must stay frequent.

With adaptive sync (KWin enables VRR for fullscreen windows) the panel shows each image until the next
one. Below its range (48 Hz on common panels) it switches to frame multiplication, and a frame rate
hovering at that line flickers in brightness - the Mahzen Kayit_3 lamp at the owner's 4K settings ran
at ~47 fps. The game repeats the last image between frames when it renders that slowly on a fast
display. This plays in a private virtual KWin set to a 160 Hz mode, with ray-tracing settings heavy
enough to render below 48 fps, stands still for --seconds and counts the gaps between consecutive
presentations longer than --limit ms (default 1/48 s). Builds that log every presentation
(PUSU_LOADING_LOG "present direct|paced|hold") are measured by those; older builds by PUSU_FRAME_LOG.

Usage: play_flicker.py GAME DATA [--save FILE.psv | --chapter N] [--width W --height H] [--set KEY=VALUE]
Needs a GPU and kwin_wayland; ctest runs it only with PUSU_GPU_CHECKS=1.
"""
import argparse
import csv
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

# Real display times when the build traces them (VK_KHR_present_wait), else presentation calls.
SHOWN = re.compile(r'\s*([\d.]+) shown\b')
REAL = re.compile(r'\s*([\d.]+) present (direct|paced|hold)\b.*result=(0|1000001003)\b')
# The owner's ray-traced settings, heavier (Quality, 8 samples, no upscaling) so 1080p renders near 48 fps.
HEAVY = {'renderer': 'vulkan', 'fullscreen': '1', 'vsync': '1', 'msaa': '0', 'anisotropy': '16', 'gamma': '1', 'bloom': '1',
         'ray_tracing': '1', 'ray_shadows': '1', 'ray_reflections': '1', 'ray_ao': '1', 'ray_gi': '1', 'ray_gi_filter': '1',
         'ray_contacts': '1', 'ray_area_lights': '1', 'ray_ao_filter': '1', 'ray_caster_shadows': '1', 'ray_dynamic_lights': '1',
         'lighting_bounce': '1', 'rt_quality': '3', 'rt_samples': '8', 'hdr_tonemapping': '1', 'virtual_light_enabled': '1',
         'fsr_upscale': '0', 'fsr_frame_generation': '0', 'temporal_upscale': '0', 'enhanced_ui': '0'}


def run(args, root):
    settings = dict(HEAVY, width=str(args.width), height=str(args.height))
    for item in args.set:
        key, _, value = item.partition('=')
        settings[key] = value
    (root / 'settings.ini').write_text(''.join(f'{k}={v}\n' for k, v in settings.items()))
    kwin_home = root / 'kwin'
    (kwin_home / 'data' / 'pusu' / 'save').mkdir(parents=True)
    script = root / 'script.txt'
    if args.save:
        shutil.copy2(args.save, kwin_home / 'data' / 'pusu' / 'save' / args.save.name)
        script.write_text('60 press oyuna_devam\n')
    else:
        script.write_text('')
    trace, frames = root / 'trace.log', root / 'frames.csv'
    log = os.environ.get('PUSU_GPU_RUN_LOG')
    sock = f'pusu-play-flicker-{os.getpid()}'
    if log:
        with open(log, 'a') as f: f.write(f'{time.strftime("%Y-%m-%dT%H:%M:%S%z")} play_flicker start socket {sock}\n'); f.flush(); os.fsync(f.fileno())
    # No input for --seconds once the player is controllable, then quit (PUSU_CAMERA_DRIVE turn phase).
    env = dict(os.environ, KWIN_SOCKET=sock, KWIN_HOME=str(kwin_home), TMPDIR=str(root), PUSU_LOADING_LOG=str(trace),
               PUSU_FRAME_LOG=str(frames), PUSU_SCRIPT_STEP='0', PUSU_CAMERA_DRIVE=f'yaw=0 turn={args.seconds + 2} walk=0 settle=30')
    mode = (f'K() {{ env -u DBUS_SESSION_BUS_ADDRESS KSCREEN_BACKEND_INPROCESS=1 KSCREEN_BACKEND=KWayland timeout 20 kscreen-doctor "$@" '
            f'>/dev/null 2>&1; }}; K output.Virtual-0.addCustomMode.{args.width}.{args.height}.{args.hz * 1000}.full; '
            f'K output.Virtual-0.mode.{args.width}x{args.height}@{args.hz}; sleep 1; exec "$@"')
    command = [str(args.game), '--data', str(args.data), '--settings', str(root / 'settings.ini'), '--live-script', str(script)]
    if not args.save: command += ['--chapter', args.chapter]
    kwin = Path(__file__).resolve().parent / 'private_kwin.sh'
    proc = subprocess.Popen(['bash', str(kwin), str(args.width), str(args.height), '1', 'bash', '-c', mode, 'mode'] + command,
                            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, start_new_session=True)
    try: output = proc.communicate(timeout=170)[0]
    except subprocess.TimeoutExpired:
        os.killpg(proc.pid, 9); output = proc.communicate()[0]
    finally:
        try: os.killpg(proc.pid, 9)
        except ProcessLookupError: pass
        if log:
            with open(log, 'a') as f: f.write(f'{time.strftime("%Y-%m-%dT%H:%M:%S%z")} play_flicker end socket {sock}\n'); f.flush(); os.fsync(f.fileno())
    return output, trace, frames


def presents(trace, frames, seconds):
    """Presentation times (ms) over the last `seconds` of the still phase."""
    times = []
    if trace.exists():
        lines = trace.read_text(errors='replace').splitlines()
        times = [float(m.group(1)) for m in map(SHOWN.match, lines) if m] or \
                [float(m.group(1)) for m in map(REAL.match, lines) if m]
    if not times and frames.exists():  # older builds: one row per presented image
        rows = [r for r in csv.DictReader(frames.open()) if r['phase'] == '1']
        times = sorted(float(r['t_ms']) for r in rows)
    if not times: return []
    end = times[-1]
    return [t for t in times if t >= end - seconds * 1000]


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('game', type=Path)
    parser.add_argument('data', type=Path)
    parser.add_argument('--save', type=Path, help='a checkpoint to load (copied), e.g. the Mahzen Kayit_3 save surlar_4_2.psv')
    parser.add_argument('--chapter', default='4', help='without --save: start this chapter (4 = Mahzen)')
    parser.add_argument('--width', type=int, default=1920)
    parser.add_argument('--height', type=int, default=1080)
    parser.add_argument('--hz', type=int, default=160, help='virtual display refresh')
    parser.add_argument('--seconds', type=float, default=6)
    parser.add_argument('--limit', type=float, default=1000 / 48)
    parser.add_argument('--set', action='append', default=[], metavar='KEY=VALUE')
    parser.add_argument('--keep', type=Path, help='copy trace.log and frames.csv here')
    args = parser.parse_args()
    args.game, args.data = args.game.resolve(), args.data.resolve()
    with tempfile.TemporaryDirectory(prefix='pusu-play-flicker-') as tmp:
        output, trace, frames = run(args, Path(tmp))
        times = presents(trace, frames, args.seconds)
        if args.keep:
            args.keep.mkdir(parents=True, exist_ok=True)
            for f in (trace, frames):
                if f.exists(): shutil.copy2(f, args.keep / f.name)
    if len(times) < 10:
        print(output[-4000:])
        sys.exit('no gameplay presentations recorded')
    gaps = [b - a for a, b in zip(times, times[1:])]
    flicker = [round(g, 1) for g in gaps if g > args.limit]
    rate = len(gaps) / ((times[-1] - times[0]) / 1000)
    print(f'{len(times)} presentations in {args.seconds:.0f} s ({rate:.1f}/s), longest gap {max(gaps):.1f} ms, '
          f'{len(flicker)} gaps > {args.limit:.1f} ms: {flicker[:20]}')
    sys.exit(1 if flicker else 0)

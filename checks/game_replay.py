"""Check a private opening, Harabe or finale replay. Vulkan runs require sync validation."""
import argparse
import hashlib
import io
import json
import math
from pathlib import Path
from PIL import Image
import statistics
import struct


def verify_opening_audio(cues, restored_dialogue=False):
    paths = ["sound/demo/ilk_animasyon_nato.ogg", "sound/demo/ilk_animasyon_taksi.ogg",
             "sound/dialog/fatih/fatih-GAIN_01.ogg", "sound/music_1.ogg"]
    if restored_dialogue:
        paths.insert(2, "sound/dialog/bot/indoor_small/mafya-GAIN_04.ogg")
    verify_audio(cues, paths)


def verify_audio(cues, paths):
    if [cue["path"] for cue in cues] != paths:
        raise RuntimeError("missing or unexpected replay sound")
    if len({cue["id"] for cue in cues}) != len(paths):
        raise RuntimeError("replay sounds reused a playback identity")
    last = -1
    for cue in cues:
        if (cue["id"] <= 0 or not last < cue["first_tick"] <= 0xffffffff
                or not 0 <= cue["first_seconds"] < cue["furthest_seconds"] < math.inf):
            raise RuntimeError(f"invalid replay sound progression {cue}")
        last = cue["first_tick"]


def verify_capture(result):
    if len(result["evidence"]) != 1:
        raise RuntimeError("expected exactly one replay capture")
    image = Path(result["evidence"][0]).read_bytes()
    if (not image.startswith(b"\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR")
            or not image.endswith(b"\x00\x00\x00\x00IEND\xaeB`\x82")
            or struct.unpack_from(">II", image, 16) != (result["width"], result["height"])):
        raise RuntimeError("incomplete or incorrectly sized replay PNG")
    try:
        with Image.open(io.BytesIO(image), formats=["PNG"]) as capture:
            capture.verify()
        with Image.open(io.BytesIO(image), formats=["PNG"]) as capture:
            capture.load()
    except (IndexError, OSError, SyntaxError, ValueError) as error:
        raise RuntimeError("invalid or missing replay PNG pixels") from error


def verify_harabe(result):
    state = result["observed"]
    if result["id"] != "harabe_walk_reload" or state["level"] != "surlar_2":
        raise RuntimeError("expected Harabe gameplay")
    if state["updates"] < 275 or state["walked"] is not True or state["hud_checks"] != 3:
        raise RuntimeError("missing Harabe input or HUD")
    for key in ("distance", "camera_distance", "pose_changes", "shot_clip_ms", "reload_clip_ms"):
        if not 0 < state[key] < math.inf:
            raise RuntimeError(f"no progress for {key}")
    inventory = [(state[k+"magazine"], state[k+"reserve"]) for k in ("initial_", "shot_", "")]
    if inventory != [(8, 22), (7, 22), (8, 21)] or state["reloading"] is not False:
        raise RuntimeError(f"unexpected Harabe inventory {inventory}")
    updates = [state[k+"_update"] for k in ("shot", "reload", "refill")]
    if updates != [118, 152, 212]:
        raise RuntimeError(f"incorrect Harabe action timing {updates}")
    base = "sound/gun/outdoor/gun_pistol_desert/"
    cues = state["audio"]
    if not cues or cues[0]["path"] not in (base+"shoot.ogg", base+"shoot (1).ogg"):
        raise RuntimeError("missing Harabe shot")
    verify_audio(cues, [cues[0]["path"], base+"reload.ogg"])
    ticks = [state["shot_tick"], state["reload_tick"]]
    if [cue["first_tick"] for cue in cues] != ticks or ticks[1]-ticks[0] not in (1133, 1134):
        raise RuntimeError("Harabe audio does not match the 34-update interval")
    verify_capture(result)
    print(json.dumps(state))


def verify_finale(result):
    state = result["observed"]
    route = ["bitis_demosu_helikopter", "beyaz_odaya_gecis_2013", "beyaz_oda_2013",
             "bitis_demosu_2013", "end_game"]
    if result["id"] != "chapter_14_credits" or state["level"] != route[-1]:
        raise RuntimeError("expected chapter 14 through end_game")
    if not all(state[k] is True for k in ("movie", "turned", "father_scene", "final_walk")):
        raise RuntimeError("missing fullscreen movie or white room input")
    if not 60 <= state["credits_scroll"] < math.inf:
        raise RuntimeError("credits did not scroll")
    scenes = state["transitions"]
    if [s["level"] for s in scenes] != route:
        raise RuntimeError("incorrect finale scene order")
    ticks = [s["tick"] for s in scenes]
    if any(type(t) is not int or not 0 <= t <= 0xffffffff for t in ticks) or ticks != sorted(set(ticks)):
        raise RuntimeError("invalid finale scene times")
    verify_audio(state["audio"], ["sound/demo/" + name + ".ogg" for name in
                 ("fatihin_yakalanisi", "fatihin_sorgulanmasi", "beyaz_odaya_gecis", "bitis_demosu")])
    for cue, i in zip(state["audio"], (0, 0, 1, 3)):
        if not ticks[i] <= cue["first_tick"] < ticks[i+1]:
            raise RuntimeError(f"audio started outside its scene: {cue}")
    # bitis_demosu_2013 schedules son_animason_basla at +2 s, then
    # animasyonu_baslat at +3 s and buhar at +4 s from that callback.
    offset = state["audio"][-1]["first_tick"] - ticks[3]
    if not 5000 <= offset < 6000:
        raise RuntimeError(f"final sound first observed at {offset} ms, expected 5000 <= offset < 6000")
    verify_capture(result)
    print(json.dumps(dict(scene_ticks=ticks, credits_scroll=state["credits_scroll"],
                          final_sound_offset_ms=offset,
                          final_sound_furthest_seconds=state["audio"][-1]["furthest_seconds"])))


def verify_shutdown(result):
    timing = result.get("shutdown")
    if not isinstance(timing, dict) or any(type(timing.get(k)) is not int or timing[k] < 0
                                           for k in ("game_us", "platform_us", "total_us")):
        raise RuntimeError("Missing or invalid shutdown measurements")
    elapsed = result.get("total_ms")
    milestones = [result.get(k) for k in ("menu_ms", "first_level_present_ms", "control_ms")]
    if (type(elapsed) not in (float, int) or not math.isfinite(elapsed)
            or any(type(t) not in (float, int) or not math.isfinite(t) or t < 0 for t in milestones)
            or not 0 < timing["total_us"] < elapsed * 1000
            or max(milestones) + timing["total_us"] / 1000 > elapsed
            or timing["total_us"] != timing["game_us"] + timing["platform_us"]):
        raise RuntimeError("Inconsistent shutdown measurements")


def verify(directory, renderer, rays, require_audio=False, require_ao=False, require_gpu=False, require_gi=False, require_contacts=False,
           require_restore=False, require_collision=False, finale=False, restored_dialogue=False, harabe=False):
    log = (directory / "game.log").read_text(errors="replace")
    if renderer == "vulkan":
        if 'Inserted device layer "VK_LAYER_KHRONOS_validation"' not in log:
            raise RuntimeError("Vulkan validation layer insertion was not recorded")
        for line in log.splitlines():
            if "Validation Error" in line or "SYNC-HAZARD" in line or "VUID-" in line:
                raise RuntimeError(line)
    result = json.loads((directory / "report.json").read_bytes())
    if result["passed"] is not True or result["failure"]:
        raise RuntimeError(result["failure"] or "replay failed")
    verify_shutdown(result)
    if result["renderer"] != renderer or result["ray_tracing"] is not rays:
        raise RuntimeError("unexpected renderer or ray tracing setting")
    if require_ao and (renderer != "vulkan" or not rays or result.get("ray_ao") is not True):
        raise RuntimeError("expected Vulkan ray-traced ambient occlusion")
    for required, name in ((require_gi, "ray_gi"), (require_contacts, "ray_contacts")):
        if required and (renderer != "vulkan" or not rays or result.get(name) is not True):
            raise RuntimeError(f"expected Vulkan {name}")
    if harabe:
        if finale or require_audio or restored_dialogue or require_gpu or require_restore or require_collision:
            raise RuntimeError("other replay assertions cannot be combined with Harabe")
        return verify_harabe(result)
    if finale:
        if require_audio or restored_dialogue or require_gpu or require_restore or require_collision:
            raise RuntimeError("opening-only assertions cannot be combined with the finale")
        return verify_finale(result)
    state = result["observed"]
    if state["level"] != "surlar_1" or not all(state[k] is True for k in
            ("menu", "intro", "controlled", "paused", "resumed")) or not (state["distance"] > 0 and state["camera_distance"] > 0):
        raise RuntimeError(f"incomplete New Game replay {state}")
    metrics = {}
    if require_collision or "movement" in state or "door collision" in result.get("expected", ""):
        trace = state.get("movement")
        if (not isinstance(trace, dict) or trace.get("obstacle") != "int_door_04" or
                any(type(trace.get(k)) is not int for k in ("first_contact", "steps", "tick")) or
                not 0 < trace["first_contact"] < trace["steps"] or not 0 <= trace["tick"] <= 0xffffffff or
                any(type(trace.get(k)) not in (float, int) for k in ("travelled", "requested")) or
                not 0 <= trace["travelled"] < trace["requested"] < math.inf):
            raise RuntimeError(f"missing or invalid opening door collision {trace}")
        clocks = ("start_tick", "first_update_tick", "end_tick")
        if any(k in trace for k in clocks) or "movement clock" in result.get("expected", ""):
            if any(type(trace.get(k)) is not int or not 0 <= trace[k] <= 0xffffffff for k in clocks):
                raise RuntimeError("invalid opening movement clock")
            start, updated, end = (trace[k] for k in clocks)
            # The 33 ms scheduler consumes deadlines strictly before each update tick.
            first = trace["tick"] - (trace["first_contact"] - 1) * 33
            following = first + trace["steps"] * 33
            if not (start <= updated <= end and start <= first < start + 33 and end <= following < end + 33):
                raise RuntimeError(f"opening movement steps disagree with simulation clock {trace}")
            metrics.update(simulation_ms=end-start, first_update_ms=updated-start, movement_steps=trace["steps"])
    if require_restore or "checkpoint_restored" in state or "reload opening checkpoint" in result.get("expected", ""):
        distance = state.get("restore_distance")
        error = state.get("checkpoint_error")
        if (state.get("checkpoint_restored") is not True or
                not 0 < state["walk_generation"] < state["restored_generation"] or
                not 0 < result["control_ms"] <= state["checkpoint_ms"] or
                type(distance) not in (float, int) or not math.isfinite(distance) or
                type(error) not in (float, int) or not 0 <= error < distance):
            raise RuntimeError("missing opening checkpoint restore or unchanged scene")
        save = (directory / "report.json.data/pusu/save/surlar_1_0.psv").read_bytes()
        if (save[:8] != b"PUSUNSV4" or int.from_bytes(save[8:12], "little") != len(save)-44 or
                hashlib.sha256(save[44:]).digest() != save[12:44]):
            raise RuntimeError("invalid opening checkpoint envelope")
    if "door02_pause_ms" in state or "door04_pause_ms" in state or "paused doors" in result.get("expected", ""):
        for key, duration in (("door02_pause_ms", 2000), ("door04_pause_ms", 1975)):
            value = state.get(key)
            if type(value) is not int or not 1000 <= value < duration:
                raise RuntimeError(f"missed opening pause {key}={value}")
    if require_audio or restored_dialogue or "audio" in state:
        verify_opening_audio(state.get("audio", []), restored_dialogue)
    verify_capture(result)
    frames = sorted(result["frame_ms"])
    if sum(frames) < 2999.99 or not all(math.isfinite(t) and t > 0 for t in frames):
        raise RuntimeError("invalid presentation intervals")
    # The first update precedes the first timed presentation. Allow tick and JSON rounding.
    if "simulation_ms" in metrics and metrics["simulation_ms"] - metrics["first_update_ms"] + 2 < sum(result["frame_ms"][1:]):
        raise RuntimeError("simulation clock does not cover the timed presentations, check for focus loss")
    slow = frames[-math.ceil(.01 * len(frames)):]
    metrics.update(samples=len(frames), presentation_ms=sum(frames), avg_fps=1000/statistics.mean(frames),
                   low_1pct=1000/statistics.mean(slow),
                   ms={p: frames[math.ceil(len(frames)*p/100)-1] for p in (50, 95, 99)})
    gpu = result.get("gpu_frame_ms", [])
    if require_gpu and not gpu:
        raise RuntimeError("missing Vulkan GPU timestamps")
    if gpu:
        if len(gpu) != len(frames):
            raise RuntimeError("GPU and presentation sample counts differ")
        if renderer != "vulkan" or not all(type(t) in (int, float) and math.isfinite(t) and t > 0 for t in gpu):
            raise RuntimeError("invalid GPU timings")
        metrics.update(gpu_samples=len(gpu), gpu_mean_ms=statistics.mean(gpu), gpu_median_ms=statistics.median(gpu))
    print(json.dumps(metrics))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("renderer", choices=("opengl", "vulkan"))
    parser.add_argument("--rt", action="store_true")
    parser.add_argument("--ao", action="store_true", help="Require Vulkan ray-traced ambient occlusion with --rt")
    parser.add_argument("--gi", action="store_true", help="Require single-bounce indirect diffuse")
    parser.add_argument("--contacts", action="store_true", help="Require ray-traced contact shadows")
    parser.add_argument("--gpu-time", action="store_true", help="Require measured Vulkan GPU timestamps")
    parser.add_argument("--restored-dialogue", action="store_true", help="Require all opening cues including the corrected Turkish line")
    parser.add_argument("--opening-audio", action="store_true", help="Require mixer cursor evidence in the report")
    parser.add_argument("--restore", action="store_true", help="Require actual opening checkpoint reload")
    parser.add_argument("--collision", action="store_true", help="Require a blocked player sweep against door 04")
    parser.add_argument("--harabe", action="store_true", help="Verify chapter 2 actions, HUD, animation and mixer progress")
    parser.add_argument("--finale", action="store_true", help="Verify chapter 14 movement, audio and scrolling credits")
    args = parser.parse_args()
    verify(args.directory, args.renderer, args.rt, args.opening_audio, args.ao, args.gpu_time, args.gi, args.contacts, args.restore, args.collision, args.finale, args.restored_dialogue, args.harabe)

"""Real GTK preset replay. Run on a private display with dbus-run-session, PyGObject and AT-SPI."""
import argparse
import json
from pathlib import Path
import subprocess
import time

import gi
gi.require_version("Atspi", "2.0")
from gi.repository import Atspi


def children(node):
    for index in range(node.get_child_count()):
        yield node.get_child_at_index(index)


def tree(node):
    yield node
    for child in children(node):
        yield from tree(child)


def sensitive(node):
    node.clear_cache()
    return node.get_state_set().contains(Atspi.StateType.SENSITIVE)


def check(args):
    if not __debug__:
        raise RuntimeError("Replay requires Python assertions")
    out = args.out.resolve()
    out.mkdir(parents=True, mode=0o700)
    profile = out / "settings.ini"
    config = ("renderer=opengl\nmsaa=0\nanisotropy=1\nrender_scale=73\ntemporal_upscale=1\nbloom=0\nray_tracing=0\n"
              "ray_contacts=1\nray_gi_second_bounce=1\nray_gi_filter=1\nvirtual_light_enabled=1\nvirtual_light_azimuth=112\n"
              "width=1024\nheight=768\ngamepad=0\nmusic_volume=0.25\nreference_fov=87\n")
    raw = subprocess.check_output([args.bin / "pusu-game", "--capabilities"], text=True)
    (out / "capabilities.json").write_text(raw)
    backends = {b["name"]: b for b in json.loads(raw)["renderers"] if b["available"]}
    assert "opengl" in backends, "This replay needs OpenGL for its initial profile"
    if args.fsr_recovery:
        if "vulkan" in backends:
            config = config.replace("renderer=opengl", "renderer=vulkan")
        config += "fsr_upscale=1\nfsr_frame_generation=1\nhdr_tonemapping=0\n"
    ui_available = ((args.bin / "pusu-launcher").resolve().parent.parent / "share/pusu/enhanced-ui/font/fonts.lst").is_file()
    config += "enhanced_ui=1\n"
    profile.write_text(config)
    Atspi.init()
    child = subprocess.Popen([args.bin / "pusu-launcher", "--settings", profile, "--data", args.data])
    try:
        deadline = time.monotonic() + 30
        buttons = {}
        while time.monotonic() < deadline and child.poll() is None:
            for app in children(Atspi.get_desktop(0)):
                if app.get_process_id() == child.pid:
                    buttons = {n.get_name(): n for n in tree(app) if n.get_role() == Atspi.Role.PUSH_BUTTON}
                    break
            ready = "1 Original" if args.fsr_recovery else "Save settings"
            if ready in buttons and sensitive(buttons[ready]):
                break
            time.sleep(.2)
        else:
            raise RuntimeError(f"Launcher discovery did not finish. Found {list(buttons)}")

        for node in tree(app):
            if node.get_role() in (Atspi.Role.CHECK_BOX, Atspi.Role.SPIN_BUTTON, Atspi.Role.COMBO_BOX):
                for relation in node.get_relation_set():
                    if relation.get_relation_type() == Atspi.RelationType.LABELLED_BY:
                        buttons[relation.get_target(0).get_name()] = node
        game_ui = buttons["Game UI:"]
        assert sensitive(game_ui) == ui_available
        bounce = buttons["Second diffuse bounce"]
        diffuse = buttons["Filter indirect diffuse lighting"]
        temporal = buttons["Temporal upscaling"]
        fsr = buttons["FSR upscaling"]
        quality = buttons["FSR quality:"]
        generation = buttons["FSR frame generation"]
        lighting = buttons["Lighting quality:"]
        casters = buttons["Character and object shadows"]
        flashes = buttons["Muzzle flash and explosion lights"]
        # The saved profile has ray tracing off.
        assert not any(map(sensitive, (lighting, casters, flashes)))
        if not args.fsr_recovery:
            assert not any(map(sensitive, (temporal, fsr, generation)))
        assert not sensitive(diffuse)
        assert not sensitive(bounce)

        def click(name):
            if not sensitive(buttons[name]) or not buttons[name].do_action(0):
                raise RuntimeError(f"Could not activate {name}")
            time.sleep(.25)

        def save(name):
            old = profile.stat()
            click("Save settings")
            deadline = time.monotonic() + 8
            while profile.stat().st_ino == old.st_ino:
                if time.monotonic() >= deadline:
                    raise RuntimeError(f"Save timed out for {name}")
                time.sleep(.1)
            text = profile.read_text()
            (out / (name + ".ini")).write_text(text)
            result = dict(line.split("=", 1) for line in text.splitlines())
            for k in ("width", "height", "gamepad", "virtual_light_azimuth", "music_volume", "reference_fov"):
                assert f"{k}={result[k]}\n" in config, (k, result[k])
            return result

        if args.fsr_recovery:
            def enabled(value):
                assert sensitive(buttons["Save settings"]) == value
                assert sensitive(buttons["Play Pusu"]) == value

            enabled(False)
            assert sensitive(fsr) and sensitive(generation)
            click("1 Original")
            enabled(True)
            click("0 Restore saved")
            enabled(False)
            assert profile.read_text() == config
            features = backends.get("vulkan", {}).get("features", {})
            if features:
                click("Temporal upscaling")
                enabled(features["fsr_frame_generation"])
                assert profile.read_text() == config
                assert not sensitive(temporal)
                click("0 Restore saved")
            click("FSR frame generation")
            enabled(False)
            click("FSR upscaling")
            assert not sensitive(fsr) and not sensitive(generation)
            if features:
                enabled(features["temporal_upscale"])
                click("Temporal upscaling")
                assert sensitive(fsr) == features["fsr_upscale"]
            enabled(True)
            recovered = save("recovered")
            assert recovered["fsr_upscale"] == recovered["fsr_frame_generation"] == "0"
            assert not sensitive(quality)
            if features.get("fsr_upscale"):
                click("FSR upscaling")
                assert not sensitive(temporal)
                assert sensitive(generation) == features["fsr_frame_generation"]
                if sensitive(generation):
                    click("FSR frame generation")
                    click("FSR upscaling")
                    enabled(False)
                    assert sensitive(generation)
                    click("FSR upscaling")
                enabled(True)
                scaled = save("fsr-scaled")
                assert scaled["render_scale"] == "73" and scaled["fsr_upscale"] == "1"
                assert int(scaled["fsr_frame_generation"]) == features["fsr_frame_generation"]
                scale = buttons["Vulkan render scale (%):"]
                assert scaled["fsr_quality"] == "custom" and sensitive(quality)
                for index, mode in enumerate(("native", "quality", "balanced", "performance", "ultra_performance", "custom")):
                    assert quality.select_child(index)
                    time.sleep(.2)
                    assert sensitive(scale) == (mode == "custom")
                    assert save("quality-" + mode) == dict(scaled, fsr_quality=mode)
                for preset in ("1 Original", "2 Enhanced", "3 Ray-Traced"):
                    if not sensitive(buttons[preset]):
                        continue
                    click(preset)
                    if preset == "3 Ray-Traced":
                        # Balanced lighting turns MSAA off and uses temporal upscaling where supported.
                        assert sensitive(fsr) == (not features["temporal_upscale"])
                    elif preset == "2 Enhanced" and any(v in (2, 4) for v in backends["vulkan"]["hardware"]["msaa_values"]):
                        assert not sensitive(fsr)
                    assert not sensitive(generation)
                    for node in (fsr, generation):
                        node.clear_cache()
                        assert not node.get_state_set().contains(Atspi.StateType.CHECKED)
                    click("0 Restore saved")
                    assert save("restored-fsr") == scaled
                assert scale.set_current_value(100)
                time.sleep(.25)
                assert sensitive(fsr) and save("fsr-native") == dict(scaled, render_scale="100")
            (out / "result.json").write_text(json.dumps({"passed": True, "recovery": True,
                "fsr_upscale": features.get("fsr_upscale", False),
                "fsr_frame_generation": features.get("fsr_frame_generation", False)}) + "\n")
            return

        click("2 Enhanced")
        click("0 Restore saved")
        assert profile.read_text() == config
        restored = save("restored")
        assert restored["restore_opening_dialogue"] == "0"
        assert restored["buffer_use"] == "0"
        click("Buffer short Use taps")
        click("Restore missing opening dialogue")
        for line in config.splitlines():
            k, value = line.split("=")
            assert restored[k] == value, (k, restored[k])
        assert restored["rt_quality"] == "0"
        assert restored["ray_caster_shadows"] == restored["ray_dynamic_lights"] == "1"
        click("1 Original")
        original = save("original")
        assert original["rt_quality"] == "0"
        assert original["ray_caster_shadows"] == original["ray_dynamic_lights"] == "0"
        assert original["restore_opening_dialogue"] == "1"
        assert original["buffer_use"] == "1"
        assert restored["ragdolls"] == "1" and original["ragdolls"] == "0"
        assert original["enhanced_ui"] == "1"
        if ui_available:
            assert game_ui.select_child(0)
        click("Restore missing opening dialogue")
        assert original["temporal_upscale"] == "0" and not sensitive(temporal)
        assert original["renderer"] == "opengl" and original["anisotropy"] == "1"
        assert all(original[k] == "0" for k in ("msaa", "bloom", "ray_tracing", "ray_gi_second_bounce", "ray_gi_filter",
                                                "hdr_tonemapping", "virtual_light_enabled", "water_quality"))
        click("2 Enhanced")
        enhanced = save("enhanced")
        assert enhanced["restore_opening_dialogue"] == "0"
        assert enhanced["buffer_use"] == "1"
        assert enhanced["ragdolls"] == "1"
        assert enhanced["enhanced_ui"] == ("0" if ui_available else "1")
        if ui_available:
            assert game_ui.select_child(1)
            assert save("enhanced-ui") == dict(enhanced, enhanced_ui="1")
            assert game_ui.select_child(0)
        assert enhanced["temporal_upscale"] == "0" and not sensitive(temporal)
        best = backends.get("vulkan", backends["opengl"])
        assert enhanced["renderer"] == best["name"] and enhanced["ray_tracing"] == "0"
        assert enhanced["rt_quality"] == "0"
        # Enhanced leaves the lighting fields it does not own as Original saved them.
        for key in ("ray_caster_shadows", "ray_dynamic_lights", "rt_samples", "rt_volume", "lighting_bounce"):
            assert enhanced[key] == original[key], key
        assert enhanced["ray_gi_second_bounce"] == "0" and not sensitive(bounce)
        assert enhanced["ray_gi_filter"] == "0" and not sensitive(diffuse)
        assert int(enhanced["msaa"]) == max(v for v in best["hardware"]["msaa_values"] if v <= 4)
        assert int(enhanced["anisotropy"]) == max(best["hardware"]["anisotropy_values"])
        assert int(enhanced["hdr_tonemapping"]) == best["features"]["hdr_tonemapping"]
        assert int(enhanced["bloom"]) == best["features"]["bloom"]
        assert enhanced["water_quality"] == "1"
        click("1 Original")
        click("0 Restore saved")
        assert save("restored-enhanced") == enhanced
        click("Buffer short Use taps")
        assert save("use-off") == dict(enhanced, buffer_use="0")
        rt = best["features"]["hardware_ray_tracing"]
        assert sensitive(buttons["3 Ray-Traced"]) == rt
        if rt:
            click("3 Ray-Traced")
            traced = save("traced")
            features = best["features"]
            assert traced["renderer"] == "vulkan" and traced["ray_tracing"] == "1"
            assert traced["ragdolls"] == "1"
            assert traced["virtual_light_enabled"] == "0"
            # The preset is the Balanced lighting tier of the physical pipeline.
            assert traced["rt_quality"] == "2" and traced["rt_samples"] == "2" and traced["rt_volume"] == "0"
            assert traced["msaa"] == "0" and float(traced["lighting_bounce"]) == 1
            assert traced["ray_caster_shadows"] == traced["ray_dynamic_lights"] == "1"
            assert sensitive(lighting) and sensitive(casters) and sensitive(flashes)
            for key in ("ray_shadows", "ray_reflections", "ray_ao", "ray_contacts", "ray_gi", "ray_area_lights"):
                assert int(traced[key]) == features[key], key
            assert int(traced["ray_ao_filter"]) == (features["ray_ao"] and features["ray_ao_filter"])
            assert traced["ray_gi_second_bounce"] == "0"
            assert int(traced["ray_gi_filter"]) == (features["ray_gi"] and features["ray_ao"] and features["ray_ao_filter"])
            upscaled = features["temporal_upscale"]
            assert int(traced["temporal_upscale"]) == upscaled and sensitive(temporal) == upscaled
            assert traced["render_scale"] == ("67" if upscaled else "100")
            assert int(traced["anisotropy"]) == max(best["hardware"]["anisotropy_values"])
            assert int(traced["hdr_tonemapping"]) == features["hdr_tonemapping"]
            assert int(traced["bloom"]) == features["bloom"]
            assert sensitive(diffuse) == (traced["ray_gi"] == traced["ray_ao_filter"] == "1")
            assert sensitive(bounce) == best["features"]["ray_gi"]
            if sensitive(bounce):
                click("Second diffuse bounce")
                for parent in ("Ray-traced indirect diffuse lighting", "Vulkan hardware ray tracing:"):
                    click(parent)
                    assert not sensitive(bounce), parent
                    click(parent)
                    assert sensitive(bounce), parent
                custom = save("second-bounce")
                assert custom == dict(traced, ray_gi_second_bounce="1")
                for preset in ("2 Enhanced", "3 Ray-Traced"):
                    click(preset)
                    bounce.clear_cache()
                    assert not bounce.get_state_set().contains(Atspi.StateType.CHECKED), preset
                    click("0 Restore saved")
                    assert sensitive(bounce) and bounce.get_state_set().contains(Atspi.StateType.CHECKED)
                assert save("restored-second-bounce") == custom
                if traced["ray_ao_filter"] == "1":
                    # The preset already filters indirect diffuse lighting.
                    assert sensitive(diffuse) and custom["ray_gi_filter"] == "1"
                    for parent in ("Filter ray-traced ambient occlusion", "Ray-traced indirect diffuse lighting"):
                        click(parent)
                        assert not sensitive(diffuse)
                        click(parent)
                        assert sensitive(diffuse)
                    click("Filter indirect diffuse lighting")
                    assert save("diffuse-off") == dict(custom, ray_gi_filter="0")
                    click("Filter indirect diffuse lighting")
                    assert save("diffuse") == custom
            # Lighting quality applies a whole tier. Off only returns to the older ray path.
            click("3 Ray-Traced")
            assert save("traced-again") == traced
            assert lighting.select_child(3)
            time.sleep(.25)
            high = save("lighting-quality")
            assert high["rt_quality"] == "3" and high["rt_samples"] == "4" and high["rt_volume"] == "1"
            assert int(high["ray_gi_second_bounce"]) == features["ray_gi"]
            assert high["render_scale"] == ("83" if upscaled else "100")
            assert high == dict(traced, rt_quality="3", rt_samples="4", rt_volume="1",
                                ray_gi_second_bounce=high["ray_gi_second_bounce"], render_scale=high["render_scale"])
            assert lighting.select_child(0)
            time.sleep(.25)
            assert sensitive(lighting) and not sensitive(casters) and not sensitive(flashes)
            assert save("lighting-off") == dict(high, rt_quality="0")
            # Switching ray tracing on from the legacy value selects Balanced again.
            click("Vulkan hardware ray tracing:")
            assert not sensitive(lighting)
            click("Vulkan hardware ray tracing:")
            assert sensitive(lighting) and sensitive(casters) and sensitive(flashes)
            assert save("ray-switch") == traced
        (out / "result.json").write_text(json.dumps({"passed": True, "enhanced": best["name"], "rt": rt}) + "\n")
        print("Verified Original, Enhanced, Restore saved. Ray-Traced available:", rt)
    finally:
        if child.poll() is None:
            child.terminate()
        child.wait(timeout=5)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bin", type=Path)
    parser.add_argument("data", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--fsr-recovery", action="store_true",
                        help="Recover incompatible saved FSR settings and exercise available FSR controls")
    check(parser.parse_args())

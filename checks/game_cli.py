#!/usr/bin/env python3
"""Run against a built pusu-game; only the optional Mesa EGL probe requires a display."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def check(binary: Path) -> None:
    with tempfile.TemporaryDirectory(prefix="pusu-cli-") as directory:
        root = Path(directory)
        environment = dict(os.environ, HOME=str(root), XDG_DATA_HOME=str(root / "data"),
                           XDG_CONFIG_HOME=str(root / "config"),
                           SDL_VIDEODRIVER="pusu-deliberately-unavailable-driver")

        def run(*arguments: str) -> subprocess.CompletedProcess[str]:
            return subprocess.run([str(binary), *arguments], env=environment,
                                  text=True, capture_output=True, timeout=15)

        result = run("--list-renderers")
        assert result.returncode == 0, result.stderr
        backends = result.stdout.splitlines()
        assert backends and len(backends) == len(set(backends)), result.stdout
        assert set(backends) == {"opengl", "vulkan"}, backends
        assert all(name and not any(char.isspace() for char in name) for name in backends)
        assert not result.stderr, result.stderr
        help_text = run("--help")
        assert help_text.returncode == 0 and "--chapter" in help_text.stdout
        for backend in backends:
            assert run("--renderer", backend, "--help").returncode == 0
        for arguments in (("--renderer", "does-not-exist-native-renderer"),
                          ("--self-test",), ("--self-test", ""),
                          ("--self-test", str(root / "unused.json"), "--list-renderers"),
                          ("--chapter",), ("--chapter", ""), ("--chapter", "0"),
                          ("--chapter", "15"), ("--chapter", "../surlar_1"),
                          ("--chapter", "beyaz_oda"), ("--chapter", "end_game"),
                          ("--chapter", "2", "--chapter", "1"),
                          ("--chapter", "2", "--list-renderers"),
                          ("--chapter", "2", "--capabilities"),
                          ("--chapter", "3", "--self-test", str(root / "unused.json")),
                          ("--data",), ("--settings",), ("--unknown",),
                          ("--list-renderers", "--capabilities")):
            rejected = run(*arguments)
            assert rejected.returncode != 0, arguments
            assert rejected.stderr, arguments
            assert not rejected.stdout, (arguments, rejected.stdout)
            if arguments[0] == "--chapter":
                assert "chapter" in rejected.stderr.lower(), rejected.stderr
        assert not (root / "unused.json").exists()

        report = root / "failed.json"
        failure = run("--self-test", str(report), "--data", str(root / "absent"), "--renderer", "opengl")
        assert failure.returncode != 0
        original = report.read_bytes()
        observed = json.loads(original)
        assert observed["passed"] is False and observed["failure"]
        assert observed["shutdown"] is None
        source = Path(__file__).resolve().parents[1]
        if (source / ".git").exists():
            head = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=source, text=True).strip()
            assert observed["engine_commit"] == head, (observed["engine_commit"], head)
        elif (source / "cmake/source-revision.txt").is_file():
            revision = (source / "cmake/source-revision.txt").read_text().strip()
            if revision != "$Format:%H$":
                assert observed["engine_commit"] == revision, (observed["engine_commit"], revision)
        assert observed["renderer"] == "opengl" and not observed["observed"]["menu"]
        assert not observed["frame_ms"] and not observed["evidence"]
        assert run("--self-test", str(report)).returncode != 0
        assert report.read_bytes() == original

        for chapter in ("2", "surlar_2"):
            harabe = root / (chapter + ".json")
            failed = run("--chapter", chapter, "--self-test", str(harabe), "--data", str(root / "absent"))
            assert failed.returncode != 0
            result = json.loads(harabe.read_bytes())
            assert result["id"] == "harabe_walk_reload" and not result["passed"] and result["failure"]
            assert result["shutdown"] is None
            assert not result["evidence"] and not result["observed"]["walked"]

        finale = root / "finale.json"
        failed = run("--chapter", "14", "--self-test", str(finale), "--data", str(root / "absent"))
        assert failed.returncode != 0
        result = json.loads(finale.read_bytes())
        assert result["id"] == "chapter_14_credits" and not result["passed"] and result["failure"]
        assert result["shutdown"] is None
        assert not result["observed"]["transitions"] and not result["evidence"]
        assert len(result["observed"]["audio"]) == 4

        settings = root / "settings.ini"
        settings.write_text("width=not-a-number\n", encoding="utf-8")
        # Valid selectors reach the ordinary settings loader before opening a window.
        invalid_settings = run("--settings", str(settings))
        assert invalid_settings.returncode != 0 and invalid_settings.stderr
        for chapter in (*map(str, range(1, 15)), "surlar_2", "bitis_demosu_helikopter"):
            rejected = run("--chapter", chapter, "--settings", str(settings))
            assert rejected.returncode != 0 and rejected.stderr == invalid_settings.stderr, chapter
        for backend in backends:
            rejected = run("--settings", str(settings), "--renderer", backend)
            assert rejected.returncode != 0
            assert rejected.stderr
            assert settings.read_text(encoding="utf-8") == "width=not-a-number\n"
        # Both CLI overrides preserve all persisted preferences, including Vk-only floats.
        saved = ("renderer=vulkan\nray_tracing=false\nhdr_tonemapping=true\n"
                 "exposure_ev=1.23456788\nvirtual_light_enabled=false\n"
                 "mouse_sensitivity=-37.123455\n")
        settings.write_text(saved, encoding="utf-8")
        for backend in backends:
            rejected = run("--settings", str(settings), "--renderer", backend,
                           "--data", str(root / "absent-original-data"))
            assert rejected.returncode != 0 and rejected.stderr
            assert settings.read_text(encoding="utf-8") == saved
        for backend, options in (("opengl", "msaa=0\nfsr_upscale=1"),
                                 ("vulkan", "msaa=0\nfsr_frame_generation=1"),
                                 ("vulkan", "msaa=2\nfsr_upscale=1"),
                                 ("vulkan", "msaa=0\nfsr_upscale=1\ntemporal_upscale=1")):
            stale = f"renderer=vulkan\n{options}\n"
            settings.write_text(stale, encoding="utf-8")
            # A normal start turns stale FSR choices off for this session and carries on
            # (here it stops later, at the missing game data); the file stays as it was.
            rejected = run("--settings", str(settings), "--renderer", backend)
            assert rejected.returncode != 0 and "fsr" not in rejected.stderr.lower(), rejected.stderr
            assert settings.read_text(encoding="utf-8") == stale
        missing = root / "missing-settings.ini"
        for backend in backends:
            rejected = run("--settings", str(missing), "--renderer", backend,
                           "--data", str(root / "absent-original-data"))
            assert rejected.returncode != 0 and rejected.stderr
            assert not missing.exists()

        result = run("--capabilities")
        assert result.returncode == 0, result.stderr
        capabilities = json.loads(result.stdout)
        renderers = capabilities["renderers"]
        assert {renderer["name"] for renderer in renderers} == set(backends)
        # Neither real backend can initialize with the deliberately unavailable SDL driver.
        features = {"hardware_ray_tracing", "msaa", "anisotropy", "bloom", "gamma", "vsync",
                    "ray_shadows", "ray_reflections", "ray_ao", "ray_gi", "ray_contacts", "ray_area_lights", "ray_ao_filter", "temporal_upscale",
                    "fsr_upscale", "fsr_frame_generation", "hdr_tonemapping"}
        for renderer in renderers:
            assert renderer["available"] is False
            assert isinstance(renderer["error"], str) and renderer["error"]
            assert all(type(renderer["features"][name]) is bool and not renderer["features"][name]
                       for name in features)
            hardware = renderer["hardware"]
            assert type(hardware["max_msaa"]) is int and hardware["max_msaa"] >= 0
            assert type(hardware["max_anisotropy"]) is int and hardware["max_anisotropy"] >= 1
            assert all(isinstance(hardware[name], str) for name in ("vendor", "renderer", "version"))
            assert hardware["msaa_values"] == []
            assert hardware["anisotropy_values"] == []
            assert hardware["present_modes"] == []


def check_mesa_egl(binary: Path) -> None:
    """Run under Xvfb with Mesa software rendering, without requiring game data."""
    with tempfile.TemporaryDirectory(prefix="pusu-egl-") as home:
        env = dict(os.environ, HOME=home, XDG_CONFIG_HOME=home, XDG_DATA_HOME=home,
                   XDG_CACHE_HOME=home, SDL_VIDEODRIVER="x11",
                   LIBGL_ALWAYS_SOFTWARE="1")
        for version, force in (("3.3", "1"), ("3.1", "1"), ("3.3", None), ("3.1", None)):
            if force is None:
                env.pop("SDL_VIDEO_X11_FORCE_EGL", None)
            else:
                env["SDL_VIDEO_X11_FORCE_EGL"] = force
            env["MESA_GL_VERSION_OVERRIDE"] = version
            raw = subprocess.check_output([binary, "--capabilities"], env=env, timeout=30)
            gl, = (b for b in json.loads(raw)["renderers"] if b["name"] == "opengl")
            if version == "3.3":
                if not gl["available"] or not gl["hardware"]["present_modes"]:
                    raise RuntimeError(f"EGL context unavailable (force={force}): {gl}")
            elif gl["available"] or not gl.get("error"):
                raise RuntimeError(f"Unsupported EGL context accepted: {gl}")


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[2] == "--mesa-egl":
        check_mesa_egl(Path(sys.argv[1]).resolve(strict=True))
        print("X11 automatic and forced EGL accepted OpenGL 3.3 and rejected 3.1")
    elif len(sys.argv) == 2:
        check(Path(sys.argv[1]).resolve(strict=True))
        print("Native CLI consumer and unavailable-display boundaries passed")
    else:
        raise SystemExit("Usage: checks/game_cli.py /path/to/pusu-game [--mesa-egl]")

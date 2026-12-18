# Windows port plan

Status: preparation (audit and plan). Nothing here ships yet. The port starts
after the ragdoll fix (`agent/ragdoll3`) is merged.

Goal: a Windows x64 build that behaves like the Linux release: import the
original disc, install a private copy, play with OpenGL or Vulkan, ray tracing
and FSR (on by default, as on Linux), change settings in the game's own menus,
and update from GitHub inside the game with an automatic restart.
Linux behaviour stays unchanged; every Windows change sits behind `WIN32` or
`_WIN32` checks.

## 1. What is Linux-only today

Counts are per file, from `src/` at base 8cdbaeb. No file contains `_WIN32` yet.

| Area | Where (file:sites) | What breaks on Windows |
| --- | --- | --- |
| POSIX headers | `importer.cpp:6`, `game_main.cpp:4`, `updater.cpp:4`, `renderer_cube_cache.cpp:4`, `resources.cpp:3`, `settings.cpp:3`, `renderer_vulkan_cache.hpp:3`, `game_save.cpp:2`, `installer_main.cpp:1`, `renderer_cube_cache.hpp:1` | `unistd.h`, `sys/file.h`, `dirent.h`, `sys/wait.h`, `linux/fs.h`, `sys/syscall.h` do not exist |
| Directory-handle file access (`open`/`openat`/`O_NOFOLLOW`/`O_DIRECTORY`/`renameat`/`unlinkat`) | `renderer_cube_cache.cpp:19`, `resources.cpp:9`, `settings.cpp:9`, `importer.cpp:8`, `updater.cpp:7`, `game_save.cpp:4`, `game_main.cpp:4`, `renderer_vulkan_cache.hpp:4` | No `openat` family. Needs `CreateFileW` + `FILE_FLAG_OPEN_REPARSE_POINT` and handle-based checks |
| Atomic replace (`rename`, `fsync`, `mkstemp`, `mkdtemp`) | `game_save.cpp:181-199,719`, `settings.cpp:348-369`, `renderer_vulkan_cache.hpp:73`, `renderer_cube_cache.cpp:152,325`, `importer.cpp:125`, `updater.cpp:312`, `game_main.cpp:80` | Windows `rename()` refuses to overwrite: saves and settings would fail on the second write. Needs `MoveFileExW(REPLACE_EXISTING|WRITE_THROUGH)` + `FlushFileBuffers` |
| `renameat2` exchange / no-replace | `importer.cpp:145-147` (7 callers, 1061-1154) | No atomic directory exchange on Windows. Needs a two-step rename with rollback and recovery on next start |
| File locks (`flock` on a directory) | `game_main.cpp:1161`, `importer.cpp:160`, `renderer_cube_cache.cpp:231,365,410` | No `flock`, and directories cannot be locked. Needs `LockFileEx` on a lock file |
| Ownership and inode identity (`struct stat`, `st_ino`, `getuid`) | `importer.cpp:32`, `renderer_cube_cache.cpp:15`, `settings.cpp:4`, `resources.cpp:2`, `renderer_vulkan_cache.hpp:2`, `updater.cpp:2` | Needs `GetFileInformationByHandle` (volume serial + file index) |
| `/proc` | `game_main.cpp:1209`, `importer.cpp:1196` (`/proc/self/exe`); `importer.cpp:261-307` (running-game scan) | `GetModuleFileNameW`. The legacy `/proc` scan is not needed: Windows has no legacy installs and refuses to overwrite a running exe |
| Process spawn / exec | `updater.cpp:167-210` (`fork`, `pipe2`, `execl --appimage-extract`, `waitpid`, `kill`), `updater.cpp:358` (`execv`), `installer_main.cpp:34` (`execl`), `launcher_main.cpp:43,714` (`g_spawn_*`) | `CreateProcessW`. GLib spawn works on Windows but needs `gspawn-win64-helper*.exe` beside the GLib DLL |
| Environment / XDG folders | `settings.cpp:158-169,374-375`, `renderer_vulkan_cache.hpp:27-28`, `game_save.cpp:1154-1160`, `game_main.cpp:80-81,417-418`, `importer.cpp:156-158` | No `HOME`, no `setenv`. Use `%APPDATA%` / `%LOCALAPPDATA%`, keep honouring `XDG_*` overrides for test isolation (as golazo99 does). `_wputenv_s` instead of `setenv` |
| Narrow path APIs (`path.c_str()` passed to C/POSIX) | `importer.cpp:10`, `settings.cpp:6`, `game_main.cpp:5`, `renderer_vulkan_cache.hpp:3`, `game_save.cpp:3`, `updater.cpp:3`, others 1 each | `path::c_str()` is `wchar_t*` on Windows: compile errors (e.g. `fopen(path.c_str(),"wx")`, `game_main.cpp:414`) |
| GTK3 / ATK UI | `launcher_main.cpp:380` GTK + 28 GLib, `installer_main.cpp:157` GTK + 12 GLib, `setup_art.hpp:6`, `launcher_art.cpp:2` | Not ported. The launcher moves into the game's own menus on both systems (owner decision, separate work); the Windows installer gets a GTK-free front end (section 5) |
| Disc import (libarchive ISO, CUE/BIN, libmsi, GCab, GIO) | `importer.cpp:67` sites | Same libraries exist for Windows (MSYS2 UCRT64 `msitools` 0.106, `gcab` 1.6: the same versions Linux uses) |
| AppImage self-update | `updater.cpp:23` (asset name), `:167-210` (`--appimage-extract`), `:311` (`/tmp`) | Needs a Windows ZIP asset, libarchive extraction and an exe swap |
| Desktop integration | `importer.cpp:963-1010` (`.desktop` files), `installer_main.cpp:201,297` | Start Menu / Desktop `.lnk` (IShellLinkW) and an "Apps & features" uninstall entry (Linux has no uninstaller) |
| X11/EGL specific | `game_main.cpp:105-114` (X11 swap-control retry) | Guarded by the `x11` driver check already; harmless |
| Vulkan / GL loading | `renderer_vulkan.cpp:8`, `game_main.cpp:1`, `renderer.cpp:5` | Portable: SDL creates the surface; link `vulkan-1` and `opengl32`, GLEW |
| FSR 3.1 | `CMakeLists.txt:157-175`, `third_party/fidelityfx/linux.hpp` | Pure Vulkan compute, no swapchain proxy. On MinGW skip the forced `linux.hpp` (it blanks `__declspec`); shaders are compiled on the Linux host by `dxc` as today |
| Audio / video | `media.cpp:89` FFmpeg, `media.cpp:26` + `game_save.cpp:11` SDL_mixer | Portable. Build the same minimal FFmpeg 6.1.7 and SDL2_mixer/SDL2_image codecs for Windows |
| Signals | `updater.cpp:197,202` (`kill(SIGKILL)`) only | Replaced with `TerminateProcess` in the Windows updater path |
| `dlopen` | none | — |
| Case-sensitive lookups | `importer.cpp:654` `sibling_case`, `lower()` in 12 files | Windows is case-insensitive, so lookups get easier. Two disc files differing only in case would collide; the importer must refuse that |
| Unicode paths (Turkish names) | everywhere a path crosses `std::string` | Use an `activeCodePage UTF-8` manifest (narrow `argv`, `getenv`, `fopen` become UTF-8) and convert via `std::u8string`. Must prove `C:\Users\Çağrı\…` round-trips |
| GCC extensions | none (`__attribute__`, `__builtin_*`, `__int128` not used) | — |
| Linux-only test glue | `CMakeLists.txt` `check_audio_start` (`-Wl,--wrap`, already Linux-guarded), `cutscene_camera` test uses `sh -c`; `checks/importer.cpp:12`, `checks/settings.cpp:4` POSIX calls | Skip or port per test |
| Python | build time: `tools/fsr_shaders.py` (host, unchanged); ctest drivers: `checks/game_cli.py`, `checks/importer_cleanup.py`; 26 other `checks/*.py` dev drivers; packaging: `packaging/*.py` (AppImage/Ubuntu only) | Build-time Python stays on the Linux host. Windows needs its own packaging script; the two ctest drivers run the `.exe` through Wine |

Not affected: the game logic, script VM, renderer, water, ragdoll physics
(Jolt 5.3.0 builds on MinGW), shaders.

## 2. How the sibling projects do it

| Project | Toolchain | Dependencies | Launcher/UI on Windows | Package | Wine check |
| --- | --- | --- | --- | --- | --- |
| golazo99 (`/mnt/2nd4TB/FIFA99/fifa99-native/packaging/windows`) | Arch MinGW-w64 GCC 16.2, UCRT, cross from Linux; toolchain file `mingw-w64.cmake` | MSYS2 UCRT64 packages via rootless `pacman` (`sysroot.sh`), minimal FFmpeg from source | Same Qt code as Linux | Portable ZIP + thin NSIS wrapper that runs the app's own setup wizard; `makensis.exe` from MSYS2 under Wine; `SHA256SUMS` | ctest under Wine (`CMAKE_CROSSCOMPILING_EMULATOR`), private prefix, `winebus.sys=d` |
| etiyami | Same host GCC 16.2 + MSYS2 UCRT64 sysroot (no toolchain file, untracked) | All MSYS2 DLLs, unpinned | SDL3-drawn launcher/setup/updater, ZIP self-update with rollback | ZIP + 7-Zip SFX | Code runs under Wine; GL on Xvfb, Vulkan on host GPU |
| Hot Rod | Arch MinGW-w64 GCC, fully `-static` | zlib + FFmpeg from source, FetchContent | Game's own SDL UI | CPack ZIP + full NSIS MUI installer (makensis from Ubuntu Docker) | ctest under Wine in private kwin + Xwayland |
| Kabus 22 | MSVC on a GitHub Windows runner (no cross build) | vcpkg | None: GTK launcher/updater dropped, Vulkan/FSR dropped | ZIP + Inno Setup | Wine + vkd3d-proton in private kwin (Xvfb has no DRI3) |
| Toyota Trafik | Arch MinGW-w64 GCC + MSYS2 UCRT64, unpinned | MSYS2 incl. full FFmpeg (~600 packages) | Qt launcher Linux-only | ZIP + NSIS MUI | Manual Wine runs |

Owner decisions (2026-12-18): the launcher moves into the game's own menus on
Linux and Windows, with settings applied instantly (as in the Tomb Raider
Underworld port); the GTK launcher is not ported. Package: portable ZIP and
Setup.exe. Ray tracing and FSR on by default. Updates run inside the game and
restart it automatically, on Linux (AppImage) and Windows (ZIP). No Windows PC
is available: Windows verification uses Wine and Proton.

**Reuse golazo99.** It matches Pusu best: cross build on this Linux host with
the toolchain already installed, the same UI code on both systems, an NSIS
wrapper around the project's own installer (exactly Pusu's model, where
`pusu-installer` imports the disc and installs), and ctest under Wine. Take
from etiyami the ZIP self-update with rollback and `std::u8string` paths; from
Hot Rod/golazo99 the UTF-8 + PerMonitorV2 manifest and console attach; from
Kabus the hybrid-GPU exports. Improve on all of them by hash-pinning every
download (none of the references pin MSYS2 packages).

## 3. Toolchain

- Compiler: host `x86_64-w64-mingw32-gcc/g++` 16.2.0, mingw-w64-crt 14.0.0,
  UCRT (`__MSVCRT_VERSION__` = 0xE00), POSIX thread model. MSYS2 UCRT64 ships
  the same GCC 16.2 runtime, so one ABI everywhere. clang-cl/MSVC is not used:
  it cannot link the MSYS2 GTK/GLib/libmsi stack and no reference cross-builds it.
- Toolchain file: `cmake/mingw-w64.cmake` (golazo99 pattern: sysroot in
  `PUSU_W64_ROOT`, `PKG_CONFIG_LIBDIR`/`PKG_CONFIG_SYSROOT_DIR` forced to it,
  `CMAKE_CROSSCOMPILING_EMULATOR=wine`).
- Runtime linking: `-static-libgcc -static-libstdc++` for our exes;
  `libwinpthread-1.dll` and the other MSYS2 DLLs are bundled (MSYS2 DLLs need
  them anyway).
- Resources: `packaging/windows/pusu.rc.in` (icon, VERSIONINFO) and
  `pusu.manifest` (asInvoker, Windows 10+, `activeCodePage UTF-8`,
  PerMonitorV2 DPI, longPathAware, Common Controls 6).
- Subsystem: GUI for all three exes; the game attaches to the parent console so
  `--help`, `--list-renderers` and `--capabilities` still print.
- Host tools stay on Linux: `glslangValidator`, `dxc`
  (`.work/parity-1214/fsr-sdk/dxc`), Python 3, CMake, Ninja, Wine 11.23.
- Known GCC 16.2 MinGW bug: `std::ios::noreplace` with wide paths. Pusu does
  not use it (checked).

## 4. Dependencies

All downloads go under `.work/wt-windows/.work/` (never committed), each pinned
by SHA-256 in `packaging/windows/deps.lock` with its source URL.

From MSYS2 UCRT64: `packaging/windows/sysroot.sh --resolve` resolves the
package closure (49 packages) with rootless `pacman` and writes each exact file
name and SHA-256 into `deps.lock`; normal runs download exactly those files,
check the hashes and unpack them. Versions pinned on 2026-12-18:

| Need | Package | Version |
| --- | --- | --- |
| GLib/GIO (needed by libmsi and GCab only; no GTK) | `glib2` | 2.90.2 |
| MSI and CAB reading | `msitools` (libmsi), `gcab`, `libgsf` | 0.106, 1.6, 1.14.61 |
| ISO reading | `libarchive` | 3.8.11 |
| In-game updates | `curl-winssl` (Schannel: Windows certificate store), `json-c` | 8.24.0, 0.19 |
| Hashes | `openssl` (libcrypto only) | 4.1.1 |
| Compression / images | `zlib`, `libjpeg-turbo`, `libpng` | 1.4, 3.2.1, 1.6.59 |
| Rendering | `glew`, `libsquish`, `vulkan-headers`, `vulkan-loader` (import library only; the driver provides `vulkan-1.dll`) | 2.3.1, 1.15, 1.4.363 |
| SDL | `SDL2` | 2.32.10 |
| Ogg Vorbis for SDL2_mixer | `libvorbis`, `libogg` | 1.3.7, 1.3.6 |

The NSIS setup builder (`makensis.exe`, MSYS2 `nsis`) is added to the lock in the
packaging phase.

Built from source with the same host compiler (same tarballs and hashes as the
Linux recipes, so behaviour matches):

| Library | Version | Source and hash |
| --- | --- | --- |
| FFmpeg (minimal: AVI, Ogg; cinepak, mpeg4, pcm, vorbis, mp3) | 6.1.7 | `ffmpeg-6.1.7.tar.xz`, `bda602e6…2e08` (`packaging/build_media.sh`) |
| SDL2_image (TGA, JPG, PNG) | 2.8.2 | `libsdl2-image_2.8.2+dfsg.orig.tar.gz`, `8f9058ed…d171` (`packaging/build_sdl_extensions.sh`) |
| SDL2_mixer (WAVE, Vorbis) | 2.8.0 | `libsdl2-mixer_2.8.0+dfsg.orig.tar.gz`, `3832013f…d3ba` |
| Jolt Physics (static) | 5.3.0 | `cmake/Jolt.cmake` (already pinned) |
| FidelityFX FSR 3.1.6 | vendored | `third_party/fidelityfx` |

MSYS2's own FFmpeg and SDL2_mixer are not used: they pull in about 150 extra
DLLs (codecs Pusu never plays) and GPL parts.

### Building

```sh
ln -s "<worktree>/.work/w64" ~/.cache/pusu-w64      # pkg-config cannot take the ':' in the worktree path
packaging/windows/sysroot.sh ~/.cache/pusu-w64      # ~2 min with a warm download cache
cmake -S . -B build-w64 -G Ninja --toolchain cmake/mingw-w64.cmake \
  -DPUSU_W64_ROOT=$HOME/.cache/pusu-w64 -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
  -DPUSU_FSR3=ON -DPUSU_DXC=<dxc> -DPUSU_JOLT_ARCHIVE=<JoltPhysics-5.3.0.tar.gz>
ninja -C build-w64 pusu-game
packaging/windows/dll_closure.py --search ~/.cache/pusu-w64/pusu/bin \
  --search ~/.cache/pusu-w64/ucrt64/bin build-w64/bin/pusu-game.exe   # DLLs to ship; fails on msvcrt.dll
```

Windows-only code lives in `src/platform.hpp`, `src/platform_win32.cpp` and
`src/renderer_cube_cache_win32.cpp`; shared files carry small
`#ifdef _WIN32 // platform:` blocks with the Linux code unchanged under `#else`.

## 5. Installer, settings and updates on Windows

1. The player runs `Pusu-Uyanis-<v>-Windows-x64-Setup.exe` or unzips the
   portable ZIP.
2. The installer asks for the original disc image (CUE/BIN, ISO, or the MSI on
   a mounted disc such as `D:\`) and a destination (default
   `%LOCALAPPDATA%\Programs\Pusu Uyanış`, per user, no admin rights). Its
   front end is the open point below.
3. It imports the assets exactly as on Linux (libarchive, libmsi, GCab), copies
   the runtime (`bin\`, `share\`), and creates Start Menu and optional Desktop
   shortcuts plus an "Apps & features" uninstall entry
   (`pusu-installer --uninstall`). This part has no UI and is shared with
   Linux (`importer.cpp`).
4. The shortcut starts `pusu-game.exe` directly. Settings live in the game's
   own menus and apply without a restart (built by a separate agent for both
   systems).
5. Settings file: `%APPDATA%\pusu\settings.ini`. Saves and caches:
   `%LOCALAPPDATA%\pusu\`. `XDG_*` variables still override both (tests and
   Wine isolation).
6. Updates: the game checks the GitHub release, downloads
   `Pusu-Uyanis-<v>-Windows-x64.zip` (Linux: the AppImage), checks its
   SHA-256 as today, extracts it, renames the running exe aside (Windows allows
   renaming, not overwriting), swaps in the new runtime with rollback and
   restarts itself with the same profile and data. The updater code
   (`updater.cpp`, `importer.cpp::update_runtime`) stays; only its caller moves
   from the launcher into the game.

### Open point: the installer UI without GTK

The installer runs before any game data exists, so it cannot use the game's
fonts or menus.

1. **First-run import screen inside `pusu-game.exe`, drawn with SDL
   (recommended).** One program for ZIP and Setup.exe users and the owner's
   "everything in the game" direction; the screen uses only shipped art
   (`packaging/art`) and bundled text images, with the native Windows file
   picker. Most new code: about 16–22 hours.
2. NSIS Setup.exe wizard pages that call the existing command-line installer
   (`pusu-installer --install --cue … --destination …`). Least code (about
   6–8 hours) and a familiar Windows wizard, but portable-ZIP users get no UI.
3. A small native Win32 window in `pusu-installer.exe` (file picker, progress
   bar). Native look and works for the ZIP too; Windows-only code, about 10–14
   hours.

Linux keeps the GTK installer inside the AppImage until option 1 can replace
it on both systems.

## 6. Package shape

```
Pusu-Uyanis-<v>-Windows-x64.zip            portable; also the in-game update payload
  bin\pusu-game.exe pusu-installer.exe
  bin\*.dll                                 SDL2, FFmpeg, GLEW, OpenSSL, libmsi, GCab, GLib, ...
  share\pusu\                               art, enhanced UI pack, activity-lock marker
  share\doc\pusu\licenses\                  notices for every bundled library
Pusu-Uyanis-<v>-Windows-x64-Setup.exe     NSIS wrapper: unpacks the same tree to a
                                            temp folder and runs the installer
SHA256SUMS (or one .sha256 per asset, matching the Linux release)
Pusu-Uyanis-<v>-Windows-x64-sources.zip   LGPL source companion (GLib, FFmpeg, libmsi, GCab, SDL, ...)
```

The `bin\`/`share\` layout mirrors the AppImage, so the importer's runtime copy
and ownership manifest need only the `.exe` names and DLLs added. Without GTK
the tree is about 30–50 MB unpacked [estimate]. Releases stay unsigned
(SmartScreen will warn, as for all sibling projects).

## 7. Verification plan

Everything runs on this Linux host, never on the owner's desktop. There is no
Windows PC, so Wine and Proton are the Windows test systems.

1. Unit checks: the existing C++ ctests cross-built and run through Wine
   (`CMAKE_CROSSCOMPILING_EMULATOR`), private `WINEPREFIX` under
   `.work/wt-windows/.work/wine/`, `WINEDEBUG=-all`,
   `WINEDLLOVERRIDES='mscoree,mshtml=;winemenubuilder.exe=d;winebus.sys=d'`.
2. Game smoke with system Wine 11.23: `pusu-game.exe --list-renderers`,
   `--capabilities`, then chapter self-tests (`--self-test new.json --chapter
   2`) with OpenGL and with Vulkan, inside a private `kwin_wayland --virtual
   --xwayland --socket pusu-windows` under both GUI locks (`flock -o`). Vulkan
   goes through winevulkan to the host GPU, OpenGL through Wine's opengl32.
3. Ray tracing and FSR with both Wine (winevulkan) and Proton (GE-Proton11-17
   and Proton-CachyOS from `~/.local/share/Steam/compatibilitytools.d`, run
   with `proton run` and a private `STEAM_COMPAT_DATA_PATH`): the same
   self-test with the default settings (RT and FSR on), FSR upscaling and frame
   generation; `--capabilities` must report ray queries; compare screenshots
   with the Linux build of the same commit.
4. Installer: run Setup.exe and the portable ZIP flow against the original disc
   image copied into the prefix (`C:\` paths; reference projects found `/mnt`
   paths through `Z:\` break reparse-point checks), compare the imported file
   list and hashes with the Linux import, launch from the created shortcut,
   uninstall, and confirm saves survive.
5. Unicode: install into and run from a folder and user profile with Turkish
   letters (`C:\Users\Çağrı\Oyunlar\Pusu Uyanış`).
6. In-game update: serve a local "newer" ZIP (Windows) and AppImage (Linux) to
   the updater; confirm swap, rollback on a corrupted file, and the automatic
   restart into the new version with the same save.
7. Linux: full Linux build and ctest after every Windows change.

Wine and Proton are not Windows. Release notes must say the Windows build was
tested under Wine/Proton on Linux (AMD RADV), not on a Windows PC.

## 8. Phases and effort

| Phase | Work | Hours |
| --- | --- | --- |
| P0 | Toolchain file, pinned MSYS2 sysroot script + lock, FFmpeg/SDL codec builds | 5–7 |
| P1 | CMake Windows branches, `.rc`/manifest, DLL install rules | 4–6 |
| P2 | Platform layer: user folders, UTF-8/wide paths, atomic replace, temp files, locks, exe path, process start | 12–16 |
| P3 | Game boots under Wine with OpenGL and Vulkan; FSR shim; RT | 6–10 |
| P4 | Importer: disc import, directory publish without `renameat2`, `.lnk` shortcuts, uninstall entry | 12–16 |
| P5 | Installer front end without GTK (section 5, option 1) | 16–22 |
| P6 | In-game update + automatic restart, Linux AppImage and Windows ZIP (hooks into the in-game settings menu) | 14–20 |
| P7 | Packaging: ZIP, NSIS Setup.exe, DLL closure check, licences, source companion, checksums | 6–10 |
| P8 | Windows checks: ctest under Wine, private-kwin smoke harness, Proton RT/FSR runs, installer/disc, GL/Vulkan captures | 12–16 |
| P9 | Docs and release script integration (both platforms, updater asset contract) | 4–6 |
| | **Total** | **91–129** |

The in-game settings menu itself is not counted here (separate agent).

## 9. Decisions

Settled by the owner on 2026-12-18:

- Launcher: moved into the game's menus on both systems; GTK launcher not
  ported to Windows.
- Package: portable ZIP and Setup.exe.
- Ray tracing and FSR: on by default, as on Linux.
- Updates: inside the game, with an automatic restart, on Linux and Windows.

Still open: the installer front end (section 5). Recommendation: option 1,
the first-run import screen inside the game.

## 10. Risks

1. **No Windows PC.** Wine and Proton cover winevulkan ray queries and FSR on
   the host AMD GPU, but NVIDIA/Intel Windows drivers, antivirus and
   SmartScreen are only visible on a real PC. First Windows players are the
   real-hardware test; release notes must say so.
2. **Unicode paths.** Any path that passes through `std::string` without UTF-8
   handling breaks for Turkish user names. Mitigation: UTF-8 manifest,
   `std::u8string` conversion, and the Turkish-path test in section 7.
3. **Weaker atomic guarantees.** No `renameat2` exchange, no `openat`
   containment. A crash between the two renames of an install/update must be
   recovered on the next start; documented and tested.
4. **Self-replacing game.** The running game replaces its own exe and DLLs.
   Windows refuses to overwrite files in use and antivirus may hold new files
   briefly: rename aside, retry, and keep the old version until the new one
   has started.
5. **MSYS2 is a rolling repository.** Packages are pinned by hash and cached
   locally; if a pinned file disappears from the mirrors, the cache copy is the
   source of record.
6. **Licences.** GLib, FFmpeg, libmsi, GCab and SDL extensions are LGPL/zlib:
   the Windows release needs the same source companion discipline as the
   AppImage.
7. **Case-insensitive file system.** Two original files differing only in
   letter case would collide on import; the importer must refuse, not overwrite.
8. **Dependency on the in-game settings work.** The in-game update screen and
   the removal of the launcher come from the InGameSettings work; P6 waits for
   its menu hooks.

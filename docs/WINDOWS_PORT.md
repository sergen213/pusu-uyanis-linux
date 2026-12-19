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
package closure (47 packages) with rootless `pacman` and writes each exact file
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
| Ogg Vorbis for SDL2_mixer | `libvorbis`, `libogg` | 1.3.7, 1.3.6 |

The NSIS setup builder (`makensis.exe`, MSYS2 `nsis`) is added to the lock in the
packaging phase.

Built from source with the same host compiler (same tarballs and hashes as the
Linux recipes, so behaviour matches):

| Library | Version | Source and hash |
| --- | --- | --- |
| SDL2 (real SDL2; MSYS2's `SDL2` package is sdl2-compat and needs `SDL3.dll` at run time. The AppImage's Ubuntu 2.30.0 no longer builds against mingw-w64 14 headers) | 2.32.10 | `SDL2-2.32.10.tar.gz`, `5f5993c5…5165`, GitHub release |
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

## 5. Installer, settings and updates on Windows (as built)

1. **Setup wizard** (`pusu-installer.exe`, `src/installer_win32_main.cpp`, plain
   Win32 + GDI+, no GTK): the original menu art, the condensed heading and the
   Choose media -> Import -> Play strip of the Linux installer. The detected
   installed original game is prefilled; three buttons pick a disc image (CUE,
   BIN, ISO, MSI), a ZIP, or a game folder / disc drive. Default folder
   `%LOCALAPPDATA%\Programs\Pusu Uyanış` (per user, no administrator rights),
   Start menu and desktop shortcuts on by default. Setup.exe (packaging step)
   only unpacks the runtime and starts this wizard.
2. **Sources**, all validated before anything is published (shared core,
   `src/importer.cpp`, so Linux has them too):
   - the disc drive or a disc image: CUE/BIN, ISO, or the MSI with its CABs;
   - a ZIP of the disc files (goes through the disc path) or of an installed
     game (goes through the folder path);
   - an installed original game folder. Accepted only when all 9486 genuine
     files match their recorded size and SHA-256 (`src/genuine_files.inc`:
     names and hashes only, no game content; `scshot\` and `Desktop.ini` are
     copied when present but not required). The original's programs and saves
     are ignored. The imported data is byte-identical to a disc import.
3. **Detection** of the installed original (`find_original_games`): Windows
   Installer (`MsiGetComponentPathW` for Pusu.exe, `MsiGetProductInfoW`), the
   `Uninstall\{31A10036-…}` entry, then `Program Files (x86)\Pusu` and
   `Program Files\Pusu`. On Linux: the same folders in `$WINEPREFIX` and `~/.wine`.
4. **Publication without renameat2** (`src/importer_win32.cpp`): owned files are
   swapped one by one under a journal (`.pusu-swap-journal`); the old files wait
   in `.pusu-swap-backup` until the new manifest is written. Any failure, or an
   interrupted swap found on the next run, moves the old files back. Files the
   player added to the folder are never touched.
5. **Shortcuts and uninstall**: `.lnk` shortcuts (IShellLinkW) in the Start menu
   and on the desktop; an "Apps & features" entry under HKCU
   (`pusu-installer.exe --uninstall DIR`). Uninstall removes the program, the
   imported data, the shortcuts and the entry; saves and settings (user profile)
   and files the player added stay. Files in use by the uninstaller itself are
   removed by a short hidden command prompt after it exits.
6. **Portable ZIP**: `pusu-game.exe --import SOURCE [--destination DIR]`
   (default `%LOCALAPPDATA%\pusu\data`, where the game looks). Started from
   Explorer without game data, the game shows a message box with these commands.
   `--help`/`--version` print in the command prompt (console attach).
7. Settings file: `%APPDATA%\pusu\settings.ini`. Saves and caches:
   `%LOCALAPPDATA%\pusu\`. `XDG_*` variables still override both.
8. **In-game update** (YENİ SÜRÜM, `src/updater.cpp`): the Windows ZIP
   `Pusu-Windows-VERSION-x64.zip` is an asset of the same GitHub release as the
   AppImage (tags stay `vX.Y.Z-linux`, so older Linux games keep updating). The
   game checks size and the SHA-256 GitHub publishes, unpacks `bin\` and
   `share\` into `%TEMP%\pusu-update-*`, starts the new `pusu-installer.exe
   --finish-update … --wait-pid`, and exits. The installer waits for it, swaps
   the runtime (step 4), starts the new game with the same data and settings
   ("Pusu X sürümüne güncellendi.") and removes the download. Works for the
   installed copy and the portable ZIP, which ships its runtime manifest
   (`packaging/windows/make_zip.py`). A wrong checksum is shown on the page and
   nothing is installed.
9. The game holds `.pusu-native-activity.lock` inside its folder while running;
   install, update and uninstall take it exclusively.

## 6. Package shape and release script (as built)

```
Pusu-Windows-<v>-x64.zip        portable; also the in-game update payload (asset of the same GitHub release as the
                                AppImage, tag v<v>-linux)
  Pusu-Windows-<v>-x64\
    README.txt
    .pusu-native-owned           runtime manifest: lets the game update the folder in place
    bin\pusu-game.exe pusu-installer.exe
    bin\*.dll                    48 DLLs: SDL2, FFmpeg, GLEW, OpenSSL, curl, libarchive, libmsi, GCab, GLib, ...
                                 (MSYS2 DLLs unmodified, so LGPL libraries can be replaced)
    share\pusu\                  activity-lock marker, setup art (packaging/art), optional Enhanced UI pack
    share\licenses\<component>\  licence texts of every shipped component
    share\doc\pusu\              THIRD-PARTY-NOTICES.txt, LICENSE.txt, ART-NOTICE.txt
Pusu-Setup-<v>-x64.exe          NSIS wrapper (setup.nsi): unpacks bin\ and share\ to a temporary folder and runs
                                the wizard; command-line arguments are passed on (--install --source ...)
Pusu-Windows-<v>-sources.tar    project source (git archive), MSYS2 source packages of the LGPL DLLs (gcab,
                                gettext, glib2, libgsf, libiconv, libidn2, libunistring, msitools; glew and
                                libvorbis for their licence texts), FFmpeg/SDL2/SDL2_image/SDL2_mixer/Jolt archives,
                                the build recipes and SOURCES.txt (DLL -> source)
SHA256SUMS-windows
```

No game data: make_zip.py refuses data folders and original asset file types. The approved Enhanced UI pack
(the 300 restored menu and HUD files the Linux AppImage carries) is added only with `--enhanced-ui DIR`, checked
by the hash of its file list; without it the game offers the Original UI.

**Release script**:

```sh
packaging/windows/release.sh --commit <rev> [--out DIR] [--enhanced-ui DIR]
```

1. `git archive` of the commit (uncommitted changes never enter; the archive records the commit for
   `PUSU_SOURCE_COMMIT`).
2. Container `pusu-w64-toolchain:20261218` (`packaging/windows/Containerfile`): base image pinned by digest,
   packages from the Arch Linux Archive snapshot of 2026-12-18 (MinGW-w64 GCC 16.2.0-2, CRT 14.0.0-1, CMake 4.5.1,
   Ninja 1.13.2, glslang 1.4.370.0), versions checked when the image is built.
3. Inside it, offline (`--network=none`): `sysroot.sh` rebuilds the library prefix from the download cache, every
   file checked against `deps.lock`; CMake/Ninja build `pusu-game.exe`, `pusu-installer.exe`; `make_zip.py` stages
   the tree and the ZIP; `notices.py` writes the licences, the notices and the source companion. PE files carry no
   link time stamp (`--no-insert-timestamp`), ZIP and tar members have fixed times.
4. On the host: the pinned `makensis.exe` (MSYS2 nsis 3.13, `deps.lock` "tool") under Wine in a private prefix with
   no links into the home folder builds the Setup.exe; `SHA256SUMS-windows` is written.

Inputs outside git: the sysroot download cache (`PUSU_W64_CACHE`), the Jolt 5.3.0 archive (hash from
`cmake/Jolt.cmake`) and DXC for the FSR shaders. Releases stay unsigned (SmartScreen will warn).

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
| P4 | Shared import core: ZIP and installed-folder sources + genuine-file hash list, Windows publish without `renameat2`, installed-game detection, `.lnk` shortcuts, uninstall entry | 18–26 |
| P5 | Setup.exe wizard pages (source choice, detected install, browse, destination, progress) + portable `--import` path | 11–17 |
| P6 | In-game update + automatic restart, Linux AppImage and Windows ZIP (hooks into the in-game settings menu) | 14–20 |
| P7 | Packaging: ZIP, NSIS Setup.exe, DLL closure check, licences, source companion, checksums | 6–10 |
| P8 | Windows checks: ctest under Wine, private-kwin smoke harness, Proton RT/FSR runs, installer/disc, GL/Vulkan captures | 12–16 |
| P9 | Docs and release script integration (both platforms, updater asset contract) | 4–6 |
| | **Total** | **92–134** |

The in-game settings menu itself is not counted here (separate agent).

## 9. Decisions

Settled by the owner on 2026-12-18:

- Launcher: moved into the game's menus on both systems; GTK launcher not
  ported to Windows.
- Package: portable ZIP and Setup.exe.
- Ray tracing and FSR: on by default, as on Linux.
- Updates: inside the game, with an automatic restart, on Linux and Windows.
- Install: Setup.exe wizard pages do the import. Sources: CUE/BIN (and
  ISO/MSI as today), a ZIP of the game or disc files, or an already installed
  original game. Portable-ZIP users: the `--import` proposal in section 5.

No decision is open.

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

## 11. Status on 2026-12-18 (first Windows game build)

### Works

- `packaging/windows/sysroot.sh ~/.cache/pusu-w64` rebuilds the whole pinned
  dependency prefix with one command (47 MSYS2 packages + SDL2, SDL2_image,
  SDL2_mixer and FFmpeg from source, about 4 minutes with a warm download
  cache).
- `pusu-game.exe` cross-builds (GUI subsystem, UTF-8 manifest, version
  resource) and needs 22 DLLs, all in the pinned set, all UCRT.
- Under Wine 11.23 in a private KWin/Xwayland session, with the imported data
  from `.work/native-import`:
  - the intro and main menu show, and clicking "YENİ OYUN" starts chapter 1
    (OpenGL);
  - `--chapter 1` plays the chapter 1 opening on OpenGL, Vulkan (ray tracing
    on, the default) and Vulkan with FSR upscaling and frame generation;
  - GE-Proton 11-17 plays the same chapter 1 opening on Vulkan;
  - `--capabilities` reports the same as Linux: OpenGL, and Vulkan with
    hardware ray tracing (RADV through winevulkan);
  - the chapter 2 self-test (walk, save, reload) passes on OpenGL, Vulkan and
    Vulkan + FSR + frame generation (336 FSR dispatches, 335 generated frames).
    Its GPU-readback screenshots are pixel-identical to the Linux build of the
    same commit at the same settings (mean difference 0.0 for all three).
- Linux build and ctest unchanged and passing (18/18).
- A clean rebuild of the prefix into an empty folder gives the same file list.

Evidence (not committed): `.work/wt-windows/.work/evidence/`:
`menu-win-vs-linux.jpg`, `chapter1-win-vs-linux.jpg` (window captures; the
openings are timed cutscenes, so Wine and Linux frames are a few seconds
apart), `selftest-win-vs-linux.jpg` (GPU readback, identical), the single PNGs
and self-test JSON reports. The Wine/Proton harness is
`.work/wt-windows/.work/wine/{gpu.sh,kwin.sh,session.sh,compare.py}` (private
KWin `pusu-windows`, both GUI locks, private prefix).

### Found and fixed during the Wine runs

- MSYS2's SDL2 is sdl2-compat and shows "Failed loading SDL3 library": now
  real SDL2 2.32.10 is built from source. `dll_closure.py` cannot see run-time
  `LoadLibrary` dependencies like this one; the Wine boot is the check.
- Private cubemap cache paths passed 260 characters (the probe-shape folder
  name alone is ~140): long leaf names become a 33-character digest on Windows.

### Notes

- Under Wine the first level appears after 9–10 s instead of 0.6–3 s on Linux
  (first-run shader and pipeline work); not yet measured on a second run.
- Wine's mount manager gives `D:`, `E:`… to host drives at start-up; the test
  harness maps the data to `Y:`. A data folder at a drive root fails the asset
  scan on `$RECYCLE.BIN` (players never point the game at a drive root; the
  importer will refuse it).

## 12. Status on 2026-12-19 and remaining work

Done (branch `agent/win2`, on top of `int/batch3`, checked under Wine 11.23 and
GE-Proton 11-17):

| Work | State |
| --- | --- |
| Game exe polish: console attach, icon, hybrid-GPU exports | done |
| P4 import core: ZIP and installed-game sources + genuine-file list (both systems), journal publication, detection, `.lnk`, uninstall entry | done; all five sources (installed folder, ZIP of it, ISO, disc folder, ZIP of the disc files) give data identical to the Linux import |
| P5 setup wizard + portable `--import` | done (wizard: install with real pointer clicks under Wine, then Play starts the game) |
| P6 in-game update + automatic restart (Windows) | done: installed and portable 0.2.1 -> 0.2.2 restart into the new version; bad checksum refused |

| P7 packaging: portable ZIP, Setup.exe, licences, LGPL source companion, checksums | done (`packaging/windows/release.sh`, section 6) |
| P9 release script and docs | done; publication (upload to the GitHub release) is Main's step |

Two clean container builds of one commit give byte-identical ZIP, source tar and Setup.exe.

P8 checks of the release artifacts (Wine 11.23 in a prefix whose Windows user is `Kullanıcı Şğü`, so every
profile path has Turkish letters and a space; GE-Proton 11-17 for a second Windows layer):

| Check | Result |
| --- | --- |
| Setup.exe, command line, from a CUE/BIN image into a nested Turkish folder | installed; 9488 data files identical to the Linux import; shortcuts, uninstall entry |
| Folder whose files would pass 259 characters | refused before anything is copied, with the reason ("choose a shorter folder"); Windows allows longer paths only with LongPathsEnabled, and then the check steps aside |
| Setup.exe, command line, from a ZIP of the installed original | installed; 9486 asset files identical |
| Setup.exe wizard (real pointer clicks): detected installed original -> Install -> Play | installed, the game starts at the main menu |
| Portable ZIP: `--import` of the installed original | 59 s alone; then the game starts and plays |
| Game start from the Setup install: default settings, OpenGL, Vulkan + FSR + frame generation | main menu -> YENİ OYUN -> chapter 1 on all three |
| Save/load | a Linux-made checkpoint loads (OYUNA DEVAM); the game's save written on Windows loads back to the same spot |
| In-game update 0.2.1 -> 0.2.2 / failure in the middle of the swap / wrong checksum | new version restarts / old files restored byte for byte and the old game restarts with the reason / refused on the page, nothing installed |
| Uninstall | program, data, shortcuts, uninstall entry removed; saves and settings kept |
| GE-Proton: Setup.exe install from a ZIP, then the game | installed; main menu -> chapter 1 |

Not verifiable without a Windows PC: NVIDIA/Intel Windows drivers (Wine used RADV through winevulkan), SmartScreen
and antivirus behaviour, real Windows MAX_PATH handling (Wine is more lenient than Windows; installs refuse folders
that would need more than 259 characters unless RtlAreLongPathsEnabled reports long paths on), Windows Installer detection on a
real install (Wine's msiexec registration was used), a real disc drive, and HiDPI scaling of the wizard on a real
140 % desktop.

Still open: the Windows ctests through Wine (`checks/*.cpp` use POSIX calls), 6-8 h.

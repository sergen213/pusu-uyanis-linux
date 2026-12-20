# Pusu: Uyanış — native Linux

[![ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/X4J02COYWB)

A native Linux engine and installer for the Turkish game **Pusu: Uyanış**, which runs your own original game media without Wine.

## What it is

This is a reverse-engineered reimplementation of the game engine. It imports the data from your original disc image and runs it natively; the Windows executable is never run. It includes:

- **`pusu-installer`**: a GTK installer that imports your own CUE, BIN or ISO disc image and creates application-menu and optional desktop shortcuts.
- **`pusu-game`**: the engine, with an OpenGL renderer and a Vulkan renderer with optional hardware ray tracing. All settings and updates are in the game's own menus.

**Status:** in development. Native checks and selected OpenGL, Vulkan and installation tests have passed, but full campaign compatibility is not established. A user-reported flicker/noise problem is still unexplained and unfixed. Shutting the game down can take a while.

## You need the original game

The AppImage includes restored menu and HUD artwork, not the game. You need your own original Pusu: Uyanış media. The game and its media belong to their respective owners. This project is not affiliated with or endorsed by them.

## Download

Download the Linux x86-64 AppImage and `SHA256SUMS` from [GitHub Releases](https://github.com/sergen213/pusu-uyanis-linux/releases). Version 0.3.0 includes libmsi, libgcab, SDL2, SDL3, SDL2_image, SDL2_mixer, FFmpeg 6, GLEW and libsquish. You don't need to install these separately.

```sh
sha256sum --check --ignore-missing SHA256SUMS
chmod +x Pusu-Linux-0.3.0-x86_64.AppImage
./Pusu-Linux-0.3.0-x86_64.AppImage
```

**Already installed?** Newer versions install from inside the game: AYARLAR › YENİ SÜRÜM. **Coming from 0.2.1?** Its built-in updater cannot install this version: download the new AppImage once and run it. It updates your installation (your saves, settings and imported data stay) and starts the game; from then on updates happen inside the game.

If FUSE is unavailable, prefix the command with `APPIMAGE_EXTRACT_AND_RUN=1`.

## Windows

The same release has a Windows x64 build. It was tested under Wine and Proton on Linux, not on a Windows PC, so first reports from Windows players are welcome. SmartScreen may warn: the files are not signed.

- **`Pusu-Setup-VERSION-x64.exe`**: setup wizard in the game's look. It finds an installed original game by itself, or you pick the original disc (or a CUE/BIN or ISO image) or a ZIP of the game or disc files. Every file is checked against the original game. It installs for your user only (no administrator rights) into `%LOCALAPPDATA%\Programs\Pusu Uyanış`, adds Start menu and desktop shortcuts and an entry in Settings › Apps for uninstalling. Uninstalling keeps saves and settings.
- **`Pusu-Windows-VERSION-x64.zip`**: portable. Unpack it, then import the original game once from a command prompt in the folder: `bin\pusu-game.exe --import "D:\"` (disc), `--import "C:\Program Files (x86)\Pusu"` (installed game) or `--import Pusu.zip`. Then start `bin\pusu-game.exe`.
- **`Pusu-Windows-VERSION-sources.tar`**: the project source and the sources of the LGPL libraries (licences are in the ZIP under `share\licenses`).

Ray tracing and FSR are on by default where the graphics card supports them. Settings and updates work as on Linux: AYARLAR › YENİ SÜRÜM downloads the Windows ZIP of the newest release, checks it and restarts the game. Settings: `%APPDATA%\pusu\settings.ini`; saves: `%LOCALAPPDATA%\pusu`. Details: [docs/WINDOWS_PORT.md](docs/WINDOWS_PORT.md).

## Requirements

- x86-64 Linux with an Ubuntu 24.04 or compatible user space and a graphical desktop. The AppImage still uses the host's GTK 3, audio and window system, libarchive, libcurl, OpenSSL 3, json-c and graphics drivers. See the release notes for the Ubuntu packages.
- **OpenGL:** a driver with OpenGL 3.3 core.
- **Vulkan:** a Vulkan 1.2 device with descriptor indexing and buffer device addresses.
- **Vulkan ray tracing:** additionally acceleration-structure, ray-query and deferred-host-operation support. On a GPU without it, the game starts with ray tracing off and says so on the main menu (or set `ray_tracing=0`).

HDR tonemapping produces SDR output. No minimum CPU speed is established.

## Usage

The installer uses the game's own look: the menu hall, the red logo and dark panels. It shows three steps (Choose media, Import, Play) and a red progress bar. After installation, **Play Pusu** starts the game. On later starts the AppImage starts the installed game directly.

All settings are in the game's menus: AYARLAR (main menu or pause menu) › GELİŞMİŞ has the presets (Orijinal, Gelişmiş, Işın izlemeli) and every graphics, display, lighting and game option, and every change applies at once, including switching between OpenGL and Vulkan. Display changes ask for confirmation for 15 seconds. AYARLAR › YENİ SÜRÜM checks for, downloads and installs a new version and restarts the game with it. See [in-game settings](docs/IN_GAME_SETTINGS.md).

Original keeps the 4:3 composition. Enhanced makes the menu a real screen of the display's shape: the picture fills it, the menu column and logo keep their distance to the left edge, the panels and the version label to the right edge, and the mouse pointer works everywhere on screen. Text and art keep their original proportions and sharpness; nothing is stretched. Loading pictures extend beyond the original frame. Health and inventory follow the bottom corners. Both modes draw the original square marker in display pixels, without scaling it a second time with the HUD.

**Game UI** (GELİŞMİŞ › Oyun › Arayüz) defaults to **Original**. Choose **Gelişmiş** to switch to the restored menu and HUD at once. Switch back at any time. The choice is independent of graphics presets and does not change imported game files. Builds without the artwork only offer Original.

Start the game from the shortcut the installer created. You can also run the game directly against an imported data folder (paths below are from a source build; installed copies take the same options):

```sh
build/bin/pusu-game --data "$ASSET_ROOT" --renderer opengl
build/bin/pusu-game --data "$ASSET_ROOT" --renderer vulkan

# What this machine supports
build/bin/pusu-game --list-renderers
build/bin/pusu-game --capabilities
```

`--settings FILE` selects a settings file. Default data is `$XDG_DATA_HOME/pusu/data` (`~/.local/share/pusu/data`); default settings are `$XDG_CONFIG_HOME/pusu/settings.ini` (`~/.config/pusu/settings.ini`). XDG directory values must be absolute.

### Physical Vulkan lighting

For a ray-query capable GPU, start with a fresh settings file containing `renderer=vulkan` and `lighting_preset=performance` on separate lines. Pass its path with `--settings`. Existing profiles keep their current renderer. See [lighting controls](docs/LIGHTING_ARCHITECTURE.md), [performance](docs/GPU_PERFORMANCE.md) and [validation](docs/LIGHTING_VALIDATION.md).

### Keyboard menus and chapter testing

Use **N** for New Game, **C** for Continue and **L** for Load. The first arrow key establishes focus. Up and Down select controls, Left and Right change list selections, Enter activates and Escape goes back. New Game confirmation defaults to No.

To test Harabe in a separate profile, run the following command.

```sh
build/bin/pusu-game --data "$ASSET_ROOT" --chapter 2 --renderer opengl
```

Choose 1 through 14 or a native level ID. Chapter starts read your settings and print the temporary profile directory used for saves, settings changes and caches. Launch without `--chapter` for normal progression. See [current test results and remaining gaps](docs/PROGRESS.md).

For an automated check of the ending, [run the chapter 14 replay](docs/DEVELOPMENT.md#chapter-14-replay). It starts at the helicopter scene and checks that the credits scroll.

Dead enemies become [ragdoll bodies](docs/RAGDOLLS.md) the moment they die: the dying animation plays on a physical body that takes each hit where it lands, falls onto stairs and slopes instead of flying off them, and goes limp as the animation ends. Bullets and explosions keep moving the bodies afterwards. The original froze them in the last animation frame. **Fizikli cesetler** (AYARLAR › GELİŞMİŞ › Oyun, switches at once, also mid-level) and the Orijinal preset turn this off. It uses [Jolt Physics](https://github.com/jrouwe/JoltPhysics) 5.3.0 (MIT), linked statically; its licence is installed as `share/doc/pusu/JoltPhysics-LICENSE.txt`.

## Build from source

Install the dependencies listed in [Development](docs/DEVELOPMENT.md#build-requirements) (CMake 3.20+, Ninja, a C++20 compiler, GTK 3, SDL2, FFmpeg, GLEW, Vulkan, libarchive, libcurl 7.85+, json-c, libsquish, libmsi and libgcab, among others). Then:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DPUSU_MSI_ROOT=/usr -DBUILD_TESTING=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
build/bin/pusu-installer
```

Set `PUSU_MSI_ROOT` to the prefix of your libmsi/libgcab development files. The programs are built in `build/bin/`. Details, extraction-only mode and AppImage packaging: [Development](docs/DEVELOPMENT.md).

### Optional Vulkan upscaling

Build with a SPIR-V capable Linux DXC and `-DPUSU_FSR3=ON` for [AMD FSR 3.1.6 and frame generation](docs/FSR.md). Select Vulkan, set MSAA to 0, turn off temporal upscaling and enable **FSR upscaling**. Choose **FSR quality** (Native AA, Quality, Balanced, Performance, Ultra Performance or Custom). Custom retains your manual render scale. **FSR frame generation** is a separate setting. Both default off.

## Documentation

- [Development](docs/DEVELOPMENT.md) — build requirements and options, tests, extraction-only import, v0.1.1 rendering fixes, AppImage packaging and source companions.
- [Ragdoll bodies](docs/RAGDOLLS.md) — how dead enemies fall, what the original does, cost and checks.
- [Artwork notice](packaging/art/NOTICE.txt) and [artwork provenance](packaging/art/provenance.json) — origin of the installer illustration and logo.

## Contributing

Changes are accepted only as pull requests to this repository, reviewed and merged by the maintainer. See [CONTRIBUTING.md](CONTRIBUTING.md).

## License and original material

The newly authored native implementation and project-authored build, check and packaging code are © sergen213, all rights reserved, and source-available under [LICENSE](LICENSE); contributions via pull request only ([CONTRIBUTING.md](CONTRIBUTING.md)). Source and AppImages published before this change remain under **GNU GPL version 3 only** (`GPL-3.0-only`). This license does not cover original game artwork, recovered retail test fixtures/interoperability data, or upstream third-party material. Those materials retain their existing rights and applicable terms.

The installer illustration and logo are derived from original game artwork and are retained to preserve the intended UI. Their origin and transformations are recorded in [packaging/art/provenance.json](packaging/art/provenance.json), with the separate [artwork notice](packaging/art/NOTICE.txt). That notice records project-user approval, not a rights-holder public sublicensing grant. The project license does not establish permission to redistribute those images or the rest of the original game.

Original media must be obtained separately and used under its applicable terms. Linking or distributing third-party libraries introduces their own license obligations; including this source license does not satisfy dependency source, notices or relinking requirements for a binary release.

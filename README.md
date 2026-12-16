# Pusu: Uyanış — native Linux

A native Linux engine, installer and settings launcher for the Turkish game **Pusu: Uyanış**, which runs your own original game media without Wine.

## What it is

This is a reverse-engineered reimplementation of the game engine. It imports the data from your original disc image and runs it natively; the Windows executable is never run. It includes:

- **`pusu-installer`**: a GTK installer that imports your own CUE, BIN or ISO disc image and creates application-menu and optional desktop shortcuts.
- **`pusu-launcher`**: a settings launcher for graphics and audio that starts the game.
- **`pusu-game`**: the engine, with an OpenGL renderer and a Vulkan renderer with optional hardware ray tracing.

**Status:** in development. Native checks and selected OpenGL, Vulkan and installation tests have passed, but full campaign compatibility is not established. A user-reported flicker/noise problem is still unexplained and unfixed. Shutting the game down can take a while.

## You need the original game

The 0.1.12 AppImage includes restored menu and HUD artwork, not the game. You need your own original Pusu: Uyanış media. The game and its media belong to their respective owners. This project is not affiliated with or endorsed by them.

## Download

Download the Linux x86-64 AppImage and `SHA256SUMS` from [GitHub Releases](https://github.com/sergen213/pusu-uyanis-linux/releases). The 0.1.12 AppImage includes the UI pack but uses Ubuntu 24.04 system libraries. The graphical launcher needs SDL3 in addition to the game's SDL2 libraries. See the release notes for dependencies.

```sh
sha256sum --check --ignore-missing SHA256SUMS
chmod +x Pusu-Linux-0.1.12-x86_64.AppImage
./Pusu-Linux-0.1.12-x86_64.AppImage
```

**Reinstalling after a case collision** — use the 0.1.12 installer with your original CUE or BIN. It preserves unowned entries when an installer-owned directory changes capitalization. If two files still conflict, the installer reports the path and refuses to overwrite them.

Install 0.1.12 manually into a fresh directory if your existing installation uses bundled libraries. The versioned image is not an automatic update for those installations. Keep the earlier installation until you have verified that the new one runs.

## Requirements

- x86-64 Linux with an **x86-64-v3** CPU and **glibc 2.44 or newer** for the older 0.1.1 AppImage. Older distributions need a source build against their own libraries.
- A graphical desktop session.
- **OpenGL:** a driver with OpenGL 3.3 core.
- **Vulkan:** a Vulkan 1.2 device with descriptor indexing and buffer device addresses.
- **Vulkan ray tracing:** additionally acceleration-structure, ray-query and deferred-host-operation support. On a GPU without it, turn ray tracing off in the launcher (`ray_tracing=0`) before playing; the game stops with an error instead of silently falling back.

HDR tonemapping produces SDR output. No minimum CPU speed is established.

## Usage

Starting the 0.1.12 AppImage opens the launcher directly when it finds an existing native installation. Use `--setup` to reinstall or choose a different folder. After installation, **Open launcher** replaces the installer window.

Original keeps the 4:3 composition. Enhanced extends the menu and loading pictures beyond the original frame. Menu controls keep their original proportions and click targets. Health and inventory follow the bottom corners. Both modes draw the original square marker in display pixels, without scaling it a second time with the HUD.

**Game UI** defaults to **Original**. Select **Enhanced** in the launcher and press **Play** to use the restored menu and HUD. Switch back to **Original** at any time. The choice is independent of graphics presets and does not change imported game files. Builds without the artwork only offer Original. Older launchers do not recognize `enhanced_ui`; use separate settings files when switching versions.

Start the game from the shortcut the installer created; it opens the launcher. You can also run the programs directly against an imported data folder (paths below are from a source build; installed copies take the same options):

```sh
build/bin/pusu-launcher --data "$ASSET_ROOT"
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
- [Artwork notice](packaging/art/NOTICE.txt) and [artwork provenance](packaging/art/provenance.json) — origin of the installer illustration and logo.

## Contributing

Changes are accepted only as pull requests to this repository, reviewed and merged by the maintainer. See [CONTRIBUTING.md](CONTRIBUTING.md).

## License and original material

The newly authored native implementation and project-authored build, check and packaging code are © sergen213, all rights reserved, and source-available under [LICENSE](LICENSE); contributions via pull request only ([CONTRIBUTING.md](CONTRIBUTING.md)). Source and AppImages published before this change remain under **GNU GPL version 3 only** (`GPL-3.0-only`). This license does not cover original game artwork, recovered retail test fixtures/interoperability data, or upstream third-party material. Those materials retain their existing rights and applicable terms.

The installer illustration and logo are derived from original game artwork and are retained to preserve the intended UI. Their origin and transformations are recorded in [packaging/art/provenance.json](packaging/art/provenance.json), with the separate [artwork notice](packaging/art/NOTICE.txt). That notice records project-user approval, not a rights-holder public sublicensing grant. The project license does not establish permission to redistribute those images or the rest of the original game.

Original media must be obtained separately and used under its applicable terms. Linking or distributing third-party libraries introduces their own license obligations; including this source license does not satisfy dependency source, notices or relinking requirements for a binary release.

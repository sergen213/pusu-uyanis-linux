# Development

Build details, tests, packaging and release history for Pusu: Uyanış native Linux. The short build recipe is in the [README](../README.md#build-from-source).

## Build requirements

Install development headers/libraries and tools matching `CMakeLists.txt`. Distribution package names vary; the identifiers below are authoritative, not a tested cross-distro package-install recipe.

- CMake **3.20+**, **Ninja**, a **C++20** compiler, `pkg-config`, and a working Linux development toolchain.
- CMake packages: `OpenSSL` (component `Crypto`), `ZLIB`, `PNG`, `Threads`, `OpenGL`, `GLEW`, `Vulkan`.
- pkg-config modules: `libarchive`, `libcurl >= 7.85`, `gio-2.0`, `gtk+-3.0`, `json-c`, `sdl2`, `SDL2_image`, `SDL2_mixer`, `libavformat`, `libavcodec`, `libavutil`, `libswresample`, `libswscale`.
- `glslangValidator` or `glslang` for build-time Vulkan shader compilation.
- libsquish: `squish.h` and the `squish` library.
- Native libmsi: `libmsi.h` and `msi-1.0`; native libgcab: `libgcab.h` and `gcab-1.0`.
- Jolt Physics 5.3.0 source for the [ragdoll bodies](RAGDOLLS.md). `cmake/Jolt.cmake` downloads the release tarball from GitHub at configure time and checks its SHA-256. For a build without network, pass `-DPUSU_JOLT_ARCHIVE=/path/to/JoltPhysics-5.3.0.tar.gz` with a local copy of the same file. The AppImage recipe copies Jolt's licence and source record from `build/share/licenses/JoltPhysics`.
- Python 3 interpreter when `BUILD_TESTING=ON` (the default).

Both renderer stacks and the GTK/importer dependencies are required by the current build, even if you intend to use only OpenGL. Compiling does not require the original game asset library; the two retained installer/launcher PNGs are build inputs.

## Private source companion

Create a reproducible native source archive from a commit. Run from the
repository root. The path exclusions leave out the two disc-derived PNGs
and historical release manifests. Keep the archive private. It does not
establish permission to distribute the game, project or dependency sources.

```sh
set -eo pipefail
out=$(mktemp -d)
rev=$(git rev-parse --verify HEAD)
name="pusu-native-$rev"
git archive --format=tar --prefix="$name/" "$rev" -- \
    . ':(exclude)packaging/art/*.png' ':(exclude)packaging/public-provenance.json' \
    ':(exclude)packaging/licenses/pusu-native/public-build.json' \
    | gzip -n > "$out/$name.tar.gz"
(cd "$out" && sha256sum "$name.tar.gz" > SHA256SUMS && tar xzf "$name.tar.gz")
test "$(cat "$out/$name/cmake/source-revision.txt")" = "$rev"
cmake -S "$out/$name" -B "$out/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DPUSU_SETUP_ART_DIR="$PWD/packaging/art" -DPUSU_MSI_ROOT="$PWD/.work/disc/tools/usr"
```

Adjust the MSI development prefix as in the normal build. The optional
FSR build still needs DXC. For AppImage packaging, supply the matching
local PNGs with `--art` and `--icon` and their record with `--art-provenance`.
The normal checkout uses its existing artwork by default.

Git expands `cmake/source-revision.txt` for commit archives. A checkout
uses its own HEAD. A copy without Git metadata or a substituted revision
reports `unknown` unless configured with `-DPUSU_SOURCE_COMMIT=<full-sha1>`.
Conflicts and blank markers fail configuration. The marker identifies the base commit,
so record local changes separately.

The AppImage builder also requires the pinned external libthai dictionary
at `packaging/licenses/libthai/runtime-data/usr/share/libthai/thbrk.tri`,
the native dependencies, a runtime and a matching provenance file. Set
`SOURCE_DATE_EPOCH` to the commit timestamp before invoking the builder
to reproduce the image using the same tools, paths and inputs. The source
archive alone does not supply these dependencies.

For independent build directories, add `--portable-manifest` to
`packaging/build_appimage.py`. The generated manifest identifies local
inputs by filename and SHA-256. The builder still checks each original path,
owner and supplied hash before writing metadata. An unattributed private
ELF keeps its unresolved obligations and uses a digest-based notice directory.
Use paths relative to the provenance file for file selectors and notice
entries. Portable mode rejects absolute paths in those fields because the
manifest preserves supplied provenance. Keep the producer's provenance
file for the original path mapping.

Compare both images with `sha256sum` after rebuilding in separate roots.
The option leaves supplied notices, artwork records and binaries intact.
Check those separately for embedded paths. The default retains absolute
input paths for local audits. Neither mode grants permission to distribute.

## Configure, build and check

The CMake default for `PUSU_MSI_ROOT` points into the unpublished `.work/disc/tools/usr` tree. **Override it with your actual libmsi/libgcab development prefix.** For dependencies installed under `/usr`:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DPUSU_MSI_ROOT=/usr -DBUILD_TESTING=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

If SDL2_mixer is installed in a private prefix, set `PKG_CONFIG_PATH` to its
`lib/pkgconfig` directory before configuring. For local tests, also put the
prefix's `lib` directory on `LD_LIBRARY_PATH`. The build uses a relative
runtime path of `$ORIGIN/../lib`, so link-time discovery alone can leave
executables unable to load the mixer.

The optional real-media importer check creates several temporary copies of
the game and cabinet files. Use a filesystem with several GiB free. For
example, with the matching MSI and Data1.cab in the same directory, run

```sh
TMPDIR=/var/tmp build/bin/check_importer "$CUE_PATH" "$PWD/build" "$MSI_PATH"
```

The `importer_cleanup` test checks that a missing source returns an error
and leaves no private test directory behind.

If the headers/libraries use a different layout, pass all four explicit CMake cache definitions instead: `PUSU_MSI_INCLUDE` (directory containing `libmsi.h`), `PUSU_MSI_LIBRARY` (actual library file), `PUSU_GCAB_INCLUDE` (directory containing `libgcab.h`) and `PUSU_GCAB_LIBRARY` (actual library file).

Use Ninja for checkout paths containing `:`: CMake's Unix Makefiles generator emits invalid Make dependencies for those paths.

The optional prefix-copy block currently names `libmsi-1.0.so.0.0.0` and `libgcab-1.0.so.0.3.0` under the prefix's `lib/`; other layouts/versioned filenames are not validated here. The commands above describe the source configuration, not a guarantee of a clean-clone build on every distribution.

Executables are produced in `build/bin/`. CTest registers 11 checks plus a gamepad test with SDL2 2.0.14 or newer. The `ragdoll` check and the imported-data ragdoll run in `check_interface` are described in [RAGDOLLS.md](RAGDOLLS.md#checks). CTest also registers `cutscene_camera`, which replays the cutscenes of every chapter opening, the Surlar levels and the white rooms without a window. It runs only when `PUSU_ASSET_ROOT` names an original asset root (`PUSU_ASSET_ROOT="$ASSET_ROOT" ctest`) and is reported as skipped otherwise. It fails when a cinematic camera sits at the world origin, inside solid brushes or outside the visible BSP; see [cutscene parity](CUTSCENE_PARITY.md). `build/bin/check_interface` is also built, but is not registered with CTest and requires an original asset root:

```sh
build/bin/check_interface "$ASSET_ROOT"
```

Run `build/bin/check_scene_math "$ASSET_ROOT"` for the optional animation regression on the tested import. It binds 360 PA clips to `fatih.pm`, compares single and layered poses at 50 ms intervals, skins the mesh and checks loop boundaries. It also compares batch and individual transforms across 228 PKA files.

Two PA clips contain nonfinite positions and three PKA files contain incomplete records. The check reports and verifies their observed nonfinite counts. A different inventory or additional nonfinite output fails the check. A passing result establishes consistency between native paths only. It does not establish which clips play or whether their appearance matches Windows.

The interface check saves a paused music stream and tests two loads. A checksum-valid save with a position beyond the end of the track must leave the scene generation, sound ID and cursor unchanged. The valid save must prepare the stream exactly once and restore playback. Only the check build counts stream preparations.

### OpenGL on Wayland and X11

EGL can supply a valid core OpenGL context on a display without GLX. The game accepts GLEW's missing-GLX result after SDL creates the context and still checks for OpenGL 3.3 and supported presentation intervals. In a Wayland session with imported data, exercise the opening, collision and checkpoint restore without an X11 connection. Use a fresh output directory.

```sh
env -u DISPLAY SDL_VIDEODRIVER=wayland python3 -B checks/render_matrix.py build/bin/pusu-game "$ASSET_ROOT" /tmp/pusu-wayland-gl --modes opengl
```

For a Mesa software capability check with Xvfb, run the following command. It tests automatic X11 selection and forced EGL. Both must accept OpenGL 3.3 and reject 3.1. It requires no game data.

On X11, if SDL cannot reapply the initial swap interval, the game and capability probe retry once with EGL before allocating renderer resources. Setting `SDL_VIDEO_X11_FORCE_EGL=0` or `1` explicitly disables this retry. The new context must pass the same version and presentation checks. Vulkan still requires a presentable device, which Xvfb may lack.

```sh
xvfb-run -a python3 -B checks/game_cli.py build/bin/pusu-game --mesa-egl
```

### Fractional scaling and menu hit testing

Mouse input and both renderers use the same centered integer rectangle for the 1024×768 menu. When the unused vertical space is odd, the extra row sits above the menu. Full-screen effects and drawable-pixel overlays retain their separate projection.

Use an isolated OpenGL and Vulkan display that can supply a 1281×721 window and drawable. The probe builds an instrumented game from the Ninja target, reads the imported main menu, sends mouse releases through its input handler and compares the rendered rows with each possible one-row shift. It requires Python and Pillow. Choose a new output directory.

```sh
python3 -B checks/menu_viewport.py build "$ASSET_ROOT" /tmp/pusu-menu-odd
```

If the compositor rounds that size, use a display that preserves odd dimensions. The tested virtual KWin display retained 1281×721 at 125% and rounded it to 1281×723 at 150%. The separate `check_interface` test checks the New Game edge using imported control data without creating a window.

An optional native install is:

```sh
cmake --install build --prefix "$HOME/.local/opt/pusu-native"
```

This installs executables and the two UI images; it does **not** import media or create a game shortcut. The native media installer performs those steps.

## Extraction only

For extraction only, without a runtime installation or shortcuts:

```sh
build/bin/pusu-installer --extract-only "$OWN_CUE" --destination "$ASSET_ROOT"
```

Set `OWN_CUE` to your media path and `ASSET_ROOT` to the new extraction directory. CUE support is limited to one sibling quoted `BINARY` file with `TRACK 01 MODE1/2352` and `INDEX 01 00:00:00`; it is not a general multi-track disc reader. Extraction requires an absent destination.

## Rendering fixes in v0.1.1

- Menu glyphs keep the original font metrics and linear filtering, but sample only inside their atlas cells. This prevents separator lines bleeding into scaled OpenGL/Vulkan text.
- Actor death overlays use the original masked blood texture instead of a missing-resource diagnostic. Restoring an older checkpoint corrects only that specific actor-owned texture identifier; custom materials and saved color/alpha state are retained. Real engine-damage/rendering checks preserve the corpse's clothing colors in OpenGL and Vulkan; these are not full natural-combat or campaign validations.
- Vulkan shares immutable world-index uploads and uses two fence-owned acceleration-structure scratch buffers instead of separate scratch allocations per structure. Per-structure storage remains separate. Loading services the native window during GPU preparation and between complete animation-file admissions, without consuming queued application events or disabling ray tracing.

The [v0.1.1-linux release](https://github.com/sergen213/pusu-uyanis-linux/releases/tag/v0.1.1-linux) includes these fixes and its matching source/build companions. Its actual BIN/CUE GUI installation, desktop shortcuts, settings save/reload, and native OpenGL/Vulkan launches were verified. The earlier v0.1.0 AppImage does not contain the fixes; install the new version into a fresh directory to leave an existing installation untouched.

## Release sources

The public AppImage is rebuilt separately from the older private local images. Its matching source/build/relink companions preserve dependency materials and recipients' applicable source/replacement rights; publishing new source does not retroactively clear an older binary or relicense original game artwork. Download the installer and all corresponding source companions from [GitHub Releases](https://github.com/sergen213/pusu-uyanis-linux/releases).

## Packaging source

Since 0.1.13, the shared libraries, notices and corresponding sources travel inside the image. Extract it with `--appimage-extract`. See `squashfs-root/usr/share/licenses/libraries/REPLACING.txt` for rebuilding and replacing individual libraries. Their terms remain separate from the engine license. The AppImage runtime's source and relink kit are under `usr/share/licenses/appimage-runtime`. Jolt Physics is linked statically into `pusu-game`; its MIT licence, source record and the pinned `JoltPhysics-5.3.0.tar.gz` are under `usr/share/licenses/JoltPhysics`.

On Ubuntu 24.04, use the same authenticated binary and source package indexes for the build. Supply `UPSTREAM/<source-package>/` with the matching Ubuntu source files, including the `.dsc` and Debian tarball, plus `UPSTREAM/ffmpeg/ffmpeg-6.1.7.tar.xz` and `UPSTREAM/sdl3/SDL3-3.4.18.tar.gz`. Save the [ICU 74.2 license](https://raw.githubusercontent.com/unicode-org/icu/release-74-2/LICENSE) as `UPSTREAM/icu/LICENSE-74.2`; the upstream tarball has a broken link. Stage the three release binaries in `AppDir/usr/bin` and the approved UI manifest in `AppDir/usr/share/pusu`. Leave `AppDir/usr/lib` empty.

```sh
bash packaging/build_media.sh UPSTREAM media-build
python3 packaging/bundle_noble.py AppDir/usr --stage UPSTREAM media-build
python3 packaging/bundle_noble.py squashfs-root/usr --verify
python3 packaging/bundle_noble.py "$INSTALL_ROOT" --installed
```

Run the last two checks after extraction and installation respectively, with `LD_LIBRARY_PATH` unset. They reject missing libraries even if the build host has the same ABI installed.

`packaging/build_appimage.py`, `license_bundle.py`, `check_packaging.py` and `pusu.desktop` are retained as authored packaging sources. The AppImage recipe consumes the directory containing the three executables (`build/bin`, not `build`) and accepts an explicit provenance manifest. It also requires separately supplied runtime, dependency and license/source evidence.

The reviewed `packaging/public-provenance.json`, native producer recipe and selected authored runtime/library rebuild controls are published. Machine-private `packaging/provenance.json`, bulk upstream sources/notices/build evidence and generated packages remain excluded from Git. The matched release companions carry the required bulk materials, including the static runtime's recipient rebuild/relink kit; the checkout alone is not that complete material bundle. Recorded original source paths identify production inputs, not a promise that a clean checkout reproduces their filesystem layout or historical bytes. Do not bypass evidence checks or treat `--redistributable` as a license grant.

By default, validated source archives, recipes and build/relink materials remain embedded in the AppImage. Adding `--source-prefix /path/to/release/Pusu-sources` to the existing build command instead creates `Pusu-sources-001.tar`, `Pusu-sources-002.tar`, etc., beside `--output` (the prefix and binary must share a directory). These uncompressed, independently extractable companions preserve every delivered material path under `usr/share/licenses/<package>/source/`; identical bytes use earlier same-part hardlinks, never links into another part. Each complete tar is strictly below 1,900,000,000 bytes including headers/padding; an oversized material/alias group fails rather than dropping bytes. Notices and source-availability directions remain inside the full-feature AppImage, and its `usr/share/pusu/manifest.json` records companion filenames, SHA256 checksums, byte sizes and each material's archive/member location.

**Publish every numbered companion beside the matching binary**, with equivalent download access and no additional charge, not merely source URLs. Recipients must verify the recorded checksums/sizes and run `tar -xf <companion-file>` for every part into the same empty directory; package `NOTICE.txt` files identify the extracted source/recipe/build/relink paths and subsequent unpacking. The builder stages all assets privately and publishes them without replacing existing paths only after AppImage assembly succeeds. This delivery option supports the recorded GNU/MPL source-access obligations; it does not establish redistribution rights, clear unresolved provenance/artwork issues, or declare a public release ready.

The strict license bundler checks conditional delivery, not legal clearance: genuine notices suffice for supported notice-only grants, while optional source URLs/pinning and unverified optional correspondence remain audit diagnostics. GNU delivery requires hash-verified local source archives, original-ELF mapping and build materials, not necessarily a remote immutable URL. MPL-1.1/2.0 require mapped covered-source archives plus a hash-bound `source.availability_notice` identifying the MPL source and the delivered archive filenames (or the package `NOTICE.txt` archive list); MPL-1.1 additionally needs its covered build/install scripts in `source.recipe` or `source.covered_build_scripts`. MPL-2.0 does not impose a GNU whole-work recipe. Evidence-backed `licenses` overrides must resolve elected/component scope; no permissive OR branch or WITH source waiver is inferred. False `copyright_complete` audit flags are preserved, explicit unresolved duties still block strict delivery, and invalid claimed evidence remains fatal in either mode.

Nonstandard component grants can be recorded explicitly as `license_scopes: [{license, scope, delivery, terms: {path, sha256}}]`: `license` matches the exact declared component ID, `scope` identifies the included code and applicable grant, and `delivery` is `notice-only` or `source-required`. Hash-bound genuine grant/waiver terms are copied as notices; these reviewed scope attestations never silently relabel custom grants as MIT or waive GNU/MPL source duties. `source-required` retains mapped local archives and build recipes. Genuine software public-domain dedication/release notices do not require an invented copyright author.

Explicit custom optional-attribution grants retain their original author credits and hash-bound permission text. The automatic copyright-year check is skipped only when every declared component grant is genuinely public-domain or explicitly optional-attribution; a mixed MIT/BSD/GNU/MPL component does not inherit that exemption.

An explicitly evidence-backed Artistic-1.0 section 4(a) Standard Version election can use `delivery: "standard-version"` with actual source archives and hash-bound `source.availability_notice` recipient acquisition directions. This does not assert downstream corresponding-source identity or impose GNU whole-work build requirements; absent directions/source and invalid claimed evidence still fail.

### Verify a fresh AppImage installation

Use a trusted local image, an absolute path to the disc image and a fresh directory with room for two imports. Set `IMAGE` and `DISC` to the absolute paths. Run from the repository root.

```sh
set -eu
trial=$(mktemp -d)
(cd "$trial" && "$IMAGE" --appimage-extract)
export APPIMAGE_EXTRACT_AND_RUN=1
"$IMAGE" --extract-only "$DISC" --destination "$trial/reference"
"$IMAGE" --install --cue "$DISC" --destination "$trial/installed" \
    --applications-dir "$trial/applications" --desktop-dir "$trial/desktop"
python3 packaging/check_installed.py "$trial/squashfs-root" "$trial/reference" "$trial/installed"
```

The checker hashes the two imports and verifies both ownership manifests. It compares every installed runtime file with the extracted image, excluding the installer itself. It rejects missing or extra files, symlinks and a stale activity marker. Run it before adding user files. It reports the image's distribution policy. A matching installation does not establish release eligibility.

### Audio regression with imported data

On Linux with GCC or Clang and testing enabled, run the following from the repository root.

```sh
cmake --build build --target check_audio_start
SDL_AUDIODRIVER=dummy SDL_VIDEODRIVER=dummy build/bin/check_audio_start "$ASSET_ROOT"
```

Named 3D sources now use their authored minimum distance before the mixer starts. This test checks the initial and settled gain of a sample and a stream. It also checks both output channels during playback, pause and resume for Fatih's opening line and streamed music. Dummy audio measures the final mixer buffer. Physical speaker output and retail FMOD parity are unverified.

The check also compares 4,096 stereo frames from a restored stream with uninterrupted decoding of the same imported track. It covers an exact save position, a fractional seek, Ogg page boundaries and short initial buffers. At 44.1 kHz a stored playback time of 13,312 / 44,100 seconds must restore frame 13,312. A request a quarter frame later must start at 13,313.

The opening script requests `sound/dialog/indoor_small/mafya-GAIN_04.ogg`. That path was absent in the tested import. A patched Windows file trace also failed to open it. By default the engine logs the missing request and keeps the original silence.

Enable **Eksik açılış diyaloğunu onar** (AYARLAR › GELİŞMİŞ › Oyun) or set `restore_opening_dialogue=1` in settings.ini before starting a new game. If the requested file is absent, the opening cue alone uses the supplied `sound/dialog/bot/indoor_small/mafya-GAIN_04.ogg`. The original volume and timing remain in effect, so the 6.52-second recording overlaps Fatih’s reply after about four seconds. Existing checkpoints retain their saved audio paths. No recording is bundled or changed.

For the tested import, replace `--opening-audio` with `--restored-dialogue` in the replay check below when using this option. It requires the additional voice channel to advance between the taxi and Fatih cues.

## Input and display

### Checkpoint retry

After the death animation finishes, release Return, keypad Enter or the active controller’s Back (Select) button to reload the last ordinary checkpoint saved or loaded this session. Escape opens the menu. Continue resumes the current scene when a level is already active.

### Checkpoint files

A checkpoint's snapshot (and the player stats file `player.psv`) is taken at the moment the level script saves it, exactly as before; the file itself (temporary file, fsync, rename, folder fsync) is written by a background thread (`CheckpointWriter` in `src/game_save.cpp`), so a slow or busy disk never stalls a frame. Files are written one after another in the order they were saved. Every load (death retry, OYUN YÜKLE, OYUNA DEVAM, player stats), the saved-game list and quitting first wait for pending writes (`wait_for_save_writes`). A failed write stops the game with the same error as before, one frame later, without the "Oyun kaydedildi..." line and with the previous retry checkpoint. `PUSU_TEST_SAVE_DELAY_MS=N` delays every checkpoint write by N ms for tests; ctest `save_files` (`build/bin/check_interface "$ASSET_ROOT" --saves`, skipped without `PUSU_ASSET_ROOT`) measures it (600 ms writes: no frame waits, a load right after the save reads the new file, the bytes equal the old synchronous path, two saves land in order, death retry during a pending write works).

### Display and input options

AYARLAR › GELİŞMİŞ › Ekran lists displays and fullscreen modes from SDL and applies them at once, with a 15-second confirmation.

In settings, `display_index=-1` selects automatic placement. Explicit indices start at zero. With `fullscreen=1`, `refresh_hz=0` uses the desktop. A positive rate requests an advertised fullscreen width, height and integer Hz combination. Desktop compositors control actual presentation. If a saved display or mode becomes unavailable the game starts in a window and says so. Choosing a new resolution in the original game menu clears the rate request.

`gamepad=1` enables the first mapped controller. Move with the left stick or D-pad and look with the right stick. A jumps, B crouches and X interacts. Hold the left shoulder to walk. Release the right shoulder to switch slots. Use the left trigger for aim, the right trigger for fire and Y for reload. Start sends Escape on release. In menus, use D-pad Up and Down to move, Left and Right to change a selection, A to activate and B to go back. A pauses or resumes the credits. B cancels keyboard rebinding. Menu actions take effect on release. Set `gamepad=0` to disable this input. Automated replays ignore controllers.

Enable **Kısa 'Kullan' basışlarını tut** (AYARLAR › GELİŞMİŞ › Oyun) or set `buffer_use=1` to remember a sampled Use press until the next movement update. The interaction still fires on release. This option defaults to off. It cannot recover a press and release that both occur between input samples. The chapter 9 interface check exercises a fresh checkpoint at 20 and 240 Hz with buffering enabled and checks the default at 20 Hz.

Run `build/bin/check_gamepad "$ASSET_ROOT"` for the virtual-controller
Harabe replay. After walking and reloading, the test restores one checkpoint
for each one-second right-stick hold (partial diagonal, full horizontal and
full diagonal). It compares the complete
camera matrix at each third of a second at 15, 30, 60, 120, 144 and 240
updates per second. Held stick motion is applied at each 33 ms movement
poll. During ordinary player control, camera obstruction and distance recovery
also advance on these polls. Interpolated poses still test the view against
the world, using a temporary recovery distance. The Harabe strafe check
compares 75 camera matrices per schedule and requires an obstruction.
A changed pose at a scripted handoff can still
rebind the camera between ticks. Relative mouse motion is consumed only once.
These are simulated
schedules and do not measure the display refresh rate.

For a live loading cancellation check, run on an isolated graphical session with original assets. Set `TMPDIR` outside the asset root with enough room for a copy of the import (about 830 MiB for the tested data). The temporary copy excludes `textures/cubemaps` so the engine must capture the first face. The check expects the interrupted self-test to fail and verifies that pending capture files are removed.

```sh
python3 checks/load_cancel.py build/bin/pusu-game "$ASSET_ROOT" opengl
python3 checks/load_cancel.py build/bin/pusu-game "$ASSET_ROOT" vulkan
```

## Gameplay screenshot regression

Use a fresh profile on an isolated display with imported data. Start a new game with N and wait for the first playable checkpoint. Hold F11 for 250 ms and release it. Expect one PNG under `$XDG_DATA_HOME/pusu/screenshots`. Queue a complete F11 tap between two event pumps, then hold F11 for 450 ms and release it. Expect three PNGs in total. To force the short tap into one pump, the test harness suspends only its own focused game child, queues the press and release on the private display, and always resumes the child in a cleanup block.

The screenshot action uses the current keyboard or mouse binding. Multiple presses before a drawable frame share a single capture. Auto-repeat, menu input and live shortcuts during an automated replay must not request screenshots. The imported-data `check_interface` test exercises binding lookup, release and repeat handling.

### Compare returning camera views

Run on an isolated display with a 1024×768 drawable, a Ninja build,
Pillow, the Khronos validation layer and imported data. Use a new output
directory. Pass `--no-rt` for raster-only devices.

```sh
python3 checks/camera_return.py build "$ASSET_ROOT" /var/tmp/pusu-camera-run
```

The test compiles a private driver that holds Harabe at the 120th gameplay
frame and moves the camera sideways and back. It renders three 11-frame
sweeps on each backend. The odd cycle puts repeated views on both Vulkan
frame slots. The test requires five distinct views per mode and identical
RGB pixels every time a view returns. It also checks the scene tick across
backends, validation logs and a visible difference between raster and
ray-query output. Each run keeps PNGs, settings, logs and a hash summary.

For live movement, use the same isolated display and a separate output directory.

```sh
python3 checks/camera_return.py build "$ASSET_ROOT" /var/tmp/pusu-camera-walk --walk
```

This repeats the Harabe self-test in two fresh processes per backend. It captures
22 consecutive frames around the walk at simulated ticks 3133–3833 ms and the
final gameplay frame. The test compares the camera positions and ticks across
backends and the RGB pixels within each backend. Each run must also pass the
Harabe gameplay, HUD and audio checks.

The walk also checks for a single-frame flash on two horizontal wall seams.
At 1024×768 the samples cover 121 pixels centered on (472, 339) at 3533 ms
and (600, 265) at 3600 ms, measured from the top left. A pixel counts if
its 8-bit luma drops by more than 70 relative to **both** adjacent frames.
The test records the longest run in `summary.json` under
`wall_edge_longest_run` and fails if four or more adjacent pixels flash. This catches a defect
that repeats with identical frame hashes. On RADV at revision `667a051`,
both Vulkan modes showed runs of 33 and 63 pixels and OpenGL showed zero.

On the RX 7900 XTX with RADV, two internal faces of the Harabe wall
appeared when their projected top edges rounded onto a pixel center.
The single-sample Vulkan world shader keeps vertices just below the
center on that side of the sample. It uses the internal render height
and the device's subpixel precision. MSAA uses different sample locations
and keeps its existing path. The correction applies after computing
geometric motion for FSR.

With the correction, all six walk runs measured zero at both seams.
Two floor pixels at (506, 438) and (542, 438) changed one simulation
update earlier than in OpenGL and held that value through the end of
the walk. Other drivers and resolutions still need comparison.

Only the default sweep freezes the world and hides the HUD. Both tests
use synchronous readback, which changes frame scheduling. Inspect the PNGs
for artifacts outside the sampled seams. Display presentation needs a
separate check.

### Survey cutscene cameras

Run on an isolated display with a Ninja build and imported data. Use a new output directory.

```sh
python3 checks/cutscene_camera.py build "$ASSET_ROOT" /var/tmp/pusu-cutscenes --renderer vulkan
```

The script compiles a private driver that plays the four Surlar chapters on a fixed 1/30 s clock and calls the authored cutscene functions that the chapter start does not reach. Pass `--level` for other chapters and white-room levels. Each `<level>-<renderer>/probe.log` holds one camera line per cinematic frame. A line ends in `BAD` when the eye is at the world origin, inside solid brushes or outside every visible cluster, or when most view rays hit back faces, nothing or geometry closer than twice the near plane. Flagged frames and one frame every 2 s of a cinematic are captured; `--shots 500,52000` adds capture times in milliseconds for same-time comparisons. See [cutscene parity](CUTSCENE_PARITY.md).

## Interpreting shutdown measurements

Each normal `--self-test` report records `shutdown.game_us` from loop exit
through cursor reset and destruction of the renderer, game, media and
interface. `shutdown.platform_us` covers image support, the window and its
graphics context, materials and asset storage. Their sum is
`shutdown.total_us`. These are monotonic wall-clock intervals in microseconds.
The top-level `total_ms` includes the entire replay through cleanup.

An early failure or loading cancellation has `shutdown: null` when the loop
does not exit normally. The replay checker requires complete timing in
successful reports and rejects intervals overlapping gameplay milestones.
Older reports lack these fields. Use a fresh run with the current executable.

The in-process measurement excludes writing the final report, releasing
the installation lock and OS process exit. Check the child exit status too.
The loading cancellation test above measures `quit_to_exit_ms` from sending
the termination request until the parent observes child exit.

## Opening replay

The replay verifier uses Python with Pillow to check PNG integrity and decode the captured pixels. With imported assets and a working display, run the opening replay from the repository root. Use a new report path each time. The test creates a private profile beside it and leaves the screenshot, checkpoint, cache and JSON on disk. After walking and resuming, the replay pauses again, opens Oyun Yükle with L and presses Enter. It requires a new scene generation, a changed player position and a return to gameplay with the HUD visible. The verifier checks the private checkpoint length and SHA-256 digest. Keep the test window focused. The opening plays in real time and the test times out after 300 seconds at a loop boundary.

```sh
out=$(mktemp -d)
build/bin/pusu-game --data "$ASSET_ROOT" --renderer opengl --self-test "$out/report.json" >"$out/game.log" 2>&1 &&
    python3 checks/game_replay.py "$out" opengl --opening-audio --restore --collision
```

For Vulkan, use a settings file with `ray_tracing=0` for raster or `ray_tracing=1` for hardware ray queries. This example checks raster with synchronization validation. For RT, change the value to 1 and add `--rt` to the verifier.

```sh
out=$(mktemp -d)
printf 'ray_tracing=0\n' >"$out/test.ini"
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation VK_LAYER_VALIDATE_SYNC=1 VK_LOADER_DEBUG=layer \
    build/bin/pusu-game --data "$ASSET_ROOT" --settings "$out/test.ini" --renderer vulkan \
    --self-test "$out/report.json" >"$out/game.log" 2>&1 &&
    python3 checks/game_replay.py "$out" vulkan --opening-audio --restore --collision
```

The replay checks four audio cursors, camera and player movement, the first blocked door sweep, pause, resume and checkpoint reload. [Results and limits](PROGRESS.md) describe what the replay covers.

For both opening and finale replays, the verifier checks the PNG header, dimensions and end marker. The report records output and internal dimensions at capture time, even if the display scale changes during playback. Vulkan counters cover the whole replay. `engine_commit` identifies the Git revision at build time and excludes any uncommitted changes from the identifier.

### Replay measured presentation intervals

After verifying the opening replay, run the following command with the same report directory. Keep the frame samples in their original order.

```sh
save="$out/report.json.data/pusu/save/surlar_1_0.psv"
jq -r '.frame_ms[]' "$out/report.json" |
    SDL_AUDIODRIVER=dummy build/bin/check_interface "$ASSET_ROOT" --cadence "$save" --frame-ms
```

The check restores one snapshot for each schedule. It holds forward at 30, 60, 120, 144 and 240 updates per second, then repeats with the measured intervals and a common initial clock sample. It rounds cumulative times to multiples of 2⁻²² seconds and adjusts the last interval to end at three seconds. It compares the final simulation tick, player and camera positions and matrices, movement step count, first door contact tick and sweep distances. Use the same save with other reports to isolate timing from the saved door pose.

This feeds real presentation intervals into the simulation without rendering. It cannot establish original Windows timing, physical display refresh or behavior in later encounters.

For live opening runs, compare `simulation_ms`, `first_update_ms` and `presentation_ms` in the verifier output. Simulation starts at the game tick of the checkpoint frame and ends at the tick of the capture frame. The first update can include time spent saving and presenting the checkpoint. Presentation samples begin after that presentation and omit the synchronous capture. The verifier uses the first contact tick and step number to reconstruct the first 33 ms deadline and checks the number of steps against the simulation window.

### Harabe camera shake

Run `build/bin/check_interface "$ASSET_ROOT" --cadence` without a checkpoint.
After the walking comparison, this invokes Harabe’s shipped `ekrani_salla`
function from the same restored game state at 15, 30, 60, 120, 144 and 240
updates per second. A zero-time draw must leave the player, camera and
random generator unchanged. The test compares their state after each third
of a simulated second and checks that the half-second shake expires.

During player control the recurring engine explosion timer, player camera
and particles share the movement clock. Each consumes values from the
same random sequence. The engine still checks authored script timers
during frame updates. This is a native high-refresh adaptation. The test
invokes a script directly and does not verify a campaign trigger.

### Harabe death camera

The same imported-data cadence check also applies lethal damage directly
after restoring the Harabe snapshot. At 3, 15, 30, 60, 120, 144 and 240
updates per second it compares every roll against repeated 0.3-degree
steps and samples the full view matrix at thirds of a second. The first
step is already eligible at death in this fixture. Each subsequent step
requires 34 integer milliseconds. A delayed draw carries the remaining
time into the next step. Camera collision samples the animated body on
movement polls while the rendered view follows the current body pose.
This diagnostic does not test a particular enemy encounter.

### Harabe projected light

The imported-data `--cadence` replay saves during the bright projection
and compares vertex positions, texture coordinates and the simulation
random state across a zero-time redraw and reload. It checks that the next
movement step changes the projection. A later scripted camera shake must
produce the same view and random state at 15, 30, 60, 120, 144 and 240 Hz.
This changes the random sequence compared with previous native builds.
The check covers simulation state and projection geometry only.

### Player animation timing

A separate fresh chapter 2 replay in `--cadence` compares the dependent
animation on slot 5 at 4600 ms, including the clip start tick, at the same
six rates. It verifies that the action finishes within the next second.
The controlled player now selects clips on movement polls. Scripted actors
still select at render time. The elapsed reload deadline can occur
between polls. Pose sampling continues on every draw. Player fades advance
six thousandths per millisecond and resume at the first millisecond of
full weight, including mid-fade reversals. The cadence check interrupts
crouching and walking at 75 shared boundaries. It compares the player
pose at 15, 30, 60, 120, 144 and 240 updates per second. Player
loops carry integer milliseconds so the original float truncation cannot
add a millisecond each time a different frame observes the wrap.
These scheduling changes target consistent native playback across rates.
The original clock conversion remains covered by the non-player tests.

## Chapter 2 replay

Use the installed game data to run the Harabe movement and reload scenario. The game creates a separate profile beside each new report. This diagnostic chapter start does not count as campaign progress.

```sh
out=$(mktemp -d)
build/bin/pusu-game --data "$ASSET_ROOT" --renderer opengl --chapter 2 \
    --self-test "$out/report.json" >"$out/game.log" 2>&1 &&
    python3 checks/game_replay.py "$out" opengl --harabe
```

For Vulkan use the validation environment from the opening test above, replace both occurrences of `opengl` with `vulkan` and pass `--rt` to the checker when ray queries are enabled. Use `--chapter surlar_2` as an alias for `--chapter 2`.

After clock initialization the replay supplies 1/30 second per game update, matching the imported gamepad fixture. It drives configured actions through the normal keyboard and mouse binding lookup. The scenario checks the player and camera displacement, finite bone poses, animation cursors, mixer progress and the actual HUD glyphs for 8/22, 7/22 and 8/21. Shot, reload and transfer occur at zero-based controlled updates 118, 152 and 212. These are native regression expectations. They do not establish the Windows simulation rate. Audio and presentation run on their own clocks. This replay is unsuitable for FPS measurements.

## Chapter 14 replay

Allow about seven minutes with the window focused. Start from the repository root with imported data. Omit `--chapter` for the opening replay.

```sh
out=$(mktemp -d)
build/bin/pusu-game --data "$ASSET_ROOT" --renderer opengl --chapter 14 \
    --self-test "$out/report.json" >"$out/game.log" 2>&1 &&
    python3 checks/game_replay.py "$out" opengl --finale
```

For Vulkan raster with synchronization validation, run

```sh
out=$(mktemp -d)
printf 'ray_tracing=0\n' >"$out/test.ini"
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation VK_LAYER_VALIDATE_SYNC=1 VK_LOADER_DEBUG=layer \
    build/bin/pusu-game --data "$ASSET_ROOT" --renderer vulkan --settings "$out/test.ini" \
    --chapter 14 --self-test "$out/report.json" >"$out/game.log" 2>&1 &&
    python3 checks/game_replay.py "$out" vulkan --finale
```

The replay watches the fullscreen TV overlay and moves the player through the white room using the configured movement keys. The verifier checks five scene entries in order, four advancing mixer cursors in their respective scenes, the scripted loss and return of control, at least 60 units of credit scroll and a PNG capture. The timeout is 660 seconds. This isolated start leaves the transition from chapter 13 untested. Mixer progress alone cannot establish audible balance or lip sync.

The ending script schedules a callback two seconds after its first render. That callback schedules audio three seconds later and steam four seconds later. Both the game and the verifier require the first observation of the final cue to fall between 5,000 ms inclusive and 6,000 ms exclusive, relative to the first presented scene tick. This catches playback that starts after the next event's nominal deadline.

### Loading clock regression

Use a Ninja build, Python with Pillow, imported data and a working display. The test compiles a temporary game executable and adds an eight-second delay to the last loading screen. It checks for an advancing mixer cursor during the helicopter rise, before the scripted reveal. The test uses dummy audio and an isolated profile. It leaves the installed executable unchanged.

```sh
python3 checks/loading_clock.py build "$ASSET_ROOT" --renderer opengl
python3 checks/loading_clock.py build "$ASSET_ROOT" --renderer vulkan
```

## AVI texture regression with imported data

Use Bash and FFmpeg with the imported asset root. The two native video textures alternate even and odd frames, forcing each decoder to skip samples. The checker compares every RGBA byte to a sequential decode on stdin and checks the first frame again after looping. The expected counts come from the nine imported material clips.

```bash
set -eo pipefail
root=${ASSET_ROOT%/}
for name in tv_haydarpasa_1 tv_surlar_1 Askeri_us_1 Giris_demosu_bolum_{1,2} Haydarpasa_giris_demosu Karadeniz_transfer Magara_1_giris Son_demo; do
    case "$name" in
        tv_haydarpasa_1) count=708 ;;
        tv_surlar_1) count=1160 ;;
        Giris_demosu_bolum_1) count=86 ;;
        *) count=87 ;;
    esac
    path="textures/3te_subtitle/$name.avi"
    if [[ $name == tv_* ]]; then path="textures/3te_missions/$name.avi"; fi
    ffmpeg -v error -i "$root/$path" -fps_mode passthrough -pix_fmt rgba -f rawvideo pipe:1 |
        build/bin/check_interface "$root" --compare-video "$path" "$count"
done
```

The supplied clips use 66 ms steps in the engine. This comparison samples inside each interval. Both paths use FFmpeg. This check covers indexed decoding and looping before GPU upload. It excludes gallery playback, dialogue synchronization and rendered subtitle placement.

The imported-data `check_interface` also starts chapter 14 and advances the game at 60 updates per simulated second. It checks that the helicopter scene emits a fullscreen TV overlay using `tv_surlar_1.avi` for the scripted 4,000 ms and hands off to `beyaz_odaya_gecis_2013`. This exercises the script, UI draw list and material lookup. It does not measure real-time audio sync or establish campaign completion.

### AVI clock precision

The patched Windows executable (SHA-256 `06c7030a11ad224a4eeef00026936196dbfcc4b698dfad9736b46ed7f7f1eb2f`) stores elapsed time as a float at `00401768`. It divides by 1,000, multiplies by 1,000 and divides by the integer sample duration before truncation. The x87 control word was `0x027f` at the sample comparison in a private Wine test with a TV material assigned to visible walls. This selects 53-bit precision and nearest rounding. The debugger captured one observation at 26,155 ms, sample 396 of 1,160. Wine subsequently reported a stack overflow. The observation establishes the active precision in this run. It does not directly measure any boundary where precision affects the result.

The native clock now uses double precision for the three operations after the float store. The imported interface test checks zero-based TV indices 30, 61 and 494 at 2,046, 4,092 and 32,604 ms, respectively. These predictions come from reproducing the instruction sequence with the observed x87 control word. The previous extended-precision calculation gave 31, 62 and 493. Simplifying the expression to integer division also changes the first two results. Avoid fast-math reassociation here.

### Scripted pickups and the tunnel door

Run `SDL_AUDIODRIVER=dummy build/bin/check_interface "$ASSET_ROOT"` against imported data. Chapters 6 and 9 contain the two pickup callbacks found in the 30 decoded PCS files. The check sweeps the player hull through each mesh, checks inventory and inspects active mixer channels. A point ray misses the planar card.

The Windows player dispatch at `0041648b` calls `0041f710` with no position or environment. The resulting direct lookup searches for `sound/effect/card_taken*.ogg`. The tested import has no matching file at that depth. The separate chapter script plays the named 2D source `kart_alma`, which selects the recording under `indoor_small`. Adding a fallback to that folder would risk playing it twice.

The chapter 9 check waits for the first scripted checkpoint. It tries the door before collecting the card, then restores the earlier scene to try collecting the card first. The second path also saves and reloads the card. The first update after a checkpoint load initializes the movement clock. A Use tap confined to that update can be missed.

In both paths the fixture places the player in front of the door and allows gravity to settle the player on the floor. One second of backward and right input moves toward the door from the authored heading. The closed ring must stop the player at the hull trace contact. From that position a Use press and release must start the opening sequence. The check verifies the green lock, the four animation targets and the dialogue specific to each route. Once control returns, identical input must move the whole hull across the doorway. The route to the switch from the chapter start remains unverified.

## Material texture storage

Run `build/check_interface "$ASSET_ROOT"` to check how the imported 24-bit
TGA, JPEG and 32-bit TGA samples select storage before the renderer uploads
them. With material compression enabled, RGB uses BC1 (DXT1) and RGBA uses
BC2 (DXT3). This follows the patched Windows executable's regular material
path at 00405A20. The game's TGA-first name resolution still applies to
requests ending in .JPG. Both backends share equivalent material uploads.

OpenGL uses RGBA8 when S3TC is unavailable. Vulkan checks the requested
block format before allocation. Uncompressed textures keep the existing
RGBA8 path. Font atlases, procedural colors, video and reflection captures
have separate handling. Compare each backend against its own repeat using
the [camera test](#compare-returning-camera-views). Drivers can choose
different compressed blocks from the same image.

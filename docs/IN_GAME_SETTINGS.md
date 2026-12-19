# In-game settings and updates

Status: done (steps 1–4) — every launcher setting is in the game's own menus and applies at once, updates
install from inside the game, and `pusu-launcher` is gone (§6, §7, §10). What does not apply instantly, and why,
is listed at the end of §3.

The GTK launcher (`src/launcher_main.cpp`) goes away as a settings screen. The game starts straight into its own
main menu, every launcher setting lives in the original menus and applies at once, and updates are checked,
downloaded, verified and installed from inside the game, which then restarts itself into the new version.
The disc installer keeps its own GTK window, because it runs before any game data exists.

## 1. What the reference port does (OpenUnderworld)

Read from source, `/mnt/1st4TB/Projects/openunderworld/src`:

| What | Where | How |
| --- | --- | --- |
| Menu model | `ui/Ui.hpp:221` `GraphicsOptions` | Plain struct of menu row values (indices, bools). The menu edits only this. |
| Mapping | `app/game/Graphics.hpp:73` `graphicsMenu`, `:101` `applyGraphicsMenu` | Config ⇄ menu rows, one place, sanitising combinations. |
| Live apply | `app/game/main.cpp:3164-3213` `applyGraphics` | Each frame the menu struct is compared with the last applied copy. On a change: resolve config, set effects, FOV, `setVsync`, `SDL_SetWindowFullscreen`/`SDL_SetWindowSize`; the renderer itself reads the new config next frame. |
| Persist | `app/game/main.cpp:3215-3260` `applyVolumes` | Only keys the menu changed are written back to the config file; hand edits of other keys survive. |
| Renderer switch | `app/game/main.cpp:3207` sets `swapFrom`; `:4588-4620` does the swap | At a safe point in the loop (before the frame's scene upload): create the **new** backend in a **new** window and init it; only if that works, shut the old one down, move the window over, re-upload the scene, re-pose all actors. On failure keep the old backend and put the menu row back. |
| Resolution confirm | none | OU applies display changes without a keep/revert prompt. Pusu adds one (§4.3). |
| In-game update | none | OU updates only from its Qt launcher (`launcher/main.cpp:999`, rollback). Pusu's in-game update (§6) is new work, built on Pusu's existing verified updater. |

What Pusu takes from it: a menu model separate from the settings file, one mapping layer, apply-by-diff every
frame, write only changed keys, and "build the new renderer first, swap only on success" for backend changes.

## 2. What Pusu already has

Pusu is closer to live settings than it looks:

- `game_loop` already re-applies the whole `Settings` object every frame:
  `window.apply(settings)` (`src/game_main.cpp:1028`), `media.apply_settings()` (`:1029`),
  `renderer.apply_settings(settings)` (`:1030`). Both renderers diff against their last copy
  (`renderer.cpp:333`, `renderer_vulkan.cpp:481`) and rebuild only what changed (samplers, MSAA targets,
  swapchain, FSR, ray pipelines, history).
- The original AYARLAR pages already change settings live and save them: Ekran Boyutu, Parlaklık, Efekt, Müzik,
  mouse sensitivity (`src/interface.cpp:320-328`, `write_settings` on every change).
- Exactly two things refuse to change while running, both with an exception that today would end the game:
  the renderer (`game_main.cpp:279`, "Renderer changes require a new launch") and the Vulkan ray-tracing master
  switch (`renderer_vulkan.cpp:483`, "requires a new launch"), because the ray-query device features are chosen
  when the Vulkan device is created.

So most of the work is the menu itself, guarding against invalid combinations (an exception inside
`apply_settings` must never reach `main`), and the two re-create paths.

## 3. Every launcher setting, classified

Classes: **live now** = already applied by the per-frame `apply_settings` once the value changes;
**live with work** = applies at once after a small hook; **re-create** = the GPU device or window must be rebuilt
(done while the menu is up, behind the loading screen, game state untouched); **next load** = takes effect at the
next level or checkpoint load, and the menu says so. Nothing is restart-only.

| Setting (`settings.ini` key) | Class | Reason | Plan |
| --- | --- | --- | --- |
| Renderer `renderer` | re-create | OpenGL and Vulkan need different SDL window types (`game_main.cpp:133`) | New window + new backend first, swap on success, re-prepare the current level (§5) |
| Display `display_index` | live with work | Window is placed only at creation (`game_main.cpp:135`) | `SDL_SetWindowPosition(..._CENTERED_DISPLAY(n))` or move fullscreen; keep-prompt |
| Window mode `fullscreen`, `refresh_hz` | live now | `Window::apply` → `set_fullscreen` (`game_main.cpp:169-209`) | Menu list "Pencere / Kenarlıksız tam ekran / Tam ekran W×H Hz"; keep-prompt |
| Resolution `width`, `height` | live now | `Window::apply` → `SDL_SetWindowSize` | Same list as the original Ekran Boyutu (both rows stay in sync); keep-prompt |
| VSync `vsync` | live now | GL swap interval in `Window::apply`; Vulkan marks swapchain re-create | Offer only present modes the device reports |
| FOV `reference_fov` | live with work | Camera copies it at level load (`game.cpp:160`, `:579`) | One hook to refresh `camera_fov_` when no script override is active (CameraSmooth owns `game.cpp`, agree first) |
| Render scale `render_scale` | live now | Vulkan target re-create | Disabled unless Vulkan; disabled when FSR picks the ratio |
| Temporal upscale `temporal_upscale` | live now | Vulkan target re-create | Disabled with FSR on or scale 100 % |
| FSR `fsr_upscale`, `fsr_quality`, `fsr_frame_generation` | live now | In the Vulkan `targets` diff | Menu enforces `validate_fsr` rules before committing (MSAA off, no temporal, Vulkan) |
| MSAA `msaa` | live now | GL rebuilds FBOs; Vulkan target re-create | Only sample counts the device reports |
| Anisotropy `anisotropy` | live now | Samplers refreshed | Only reported levels |
| Gamma `gamma` | live now | Per frame | The original Parlaklık row already edits it; no second row |
| Bloom `bloom` | live now | Per frame | |
| Enhanced water `water_quality` | live now | Read per frame (`renderer_vulkan_water.cpp:325`) | Vulkan only |
| HDR tone mapping, exposure `hdr_tonemapping`, `exposure_ev` | live now | History reset / target re-create | Exposure disabled when HDR is off |
| Ray tracing master `ray_tracing` | re-create | Ray-query device features are fixed at device creation (`renderer_vulkan.cpp:483`) | Rebuild the Vulkan renderer on the same window, re-prepare the level; on failure rebuild with the old value (§5) |
| Lighting quality and ray effects `rt_quality`, `rt_samples`, `rt_volume`, `lighting_bounce`, `ray_shadows`, `ray_reflections`, `ray_ao`, `ray_ao_filter`, `ray_gi`, `ray_gi_second_bounce`, `ray_gi_filter`, `ray_contacts`, `ray_area_lights`, `ray_caster_shadows`, `ray_dynamic_lights` | live now | `lighting_changed` / `ray_pipelines_ready=false` in `apply_settings` | Same enable rules as the launcher's `update_backend` |
| Added sun `virtual_light_*` (7 keys) | live now | `lighting_changed` | Own tab |
| Presets (Original / Enhanced / Ray-Traced / Restore saved) | live now, or re-create if it flips renderer or ray tracing | Presets only set the keys above | Port `apply_preset`/`apply_tier` (`launcher_main.cpp:540-662`) unchanged into the new menu code |
| Game UI `enhanced_ui` | live with work | Pack chosen before assets load (`game_main.cpp:1244`); font metrics and text widths are computed when pages load | Switch the asset root, reload fonts, pages and HUD, drop cached UI textures in both renderers; only from the menu |
| Mouse sensitivity `mouse_sensitivity` | live now | Original Duyarlılık row | Unchanged |
| Gamepad `gamepad` | live with work | Controller opened once (`game_main.cpp:876`) | `emplace()`/`reset()` the gamepad when the value flips |
| Buffer Use taps `buffer_use` | live now | Read every tick (`game.cpp:700`) | |
| Ragdolls `ragdolls` | live with work | The ragdoll world is built at level load (`game_ragdoll.cpp` `begin_ragdolls`) | `Game::switch_ragdolls`: off parks the world, so bodies lie still exactly where they are; on resumes it (or builds it mid-level); a body whose dying clip ended while off keeps its last frame, one still dying falls as a ragdoll |
| Volumes `master_volume`, `sfx_volume`, `music_volume` | live now | `Media::apply_settings` | Master gets a new "Genel" row on the SES page |
| Restore opening dialogue `restore_opening_dialogue` | live now | Read when the opening script runs | Applies the next time that scene plays |
| File-only keys `rt_debug`, `rt_max_height`, `rt_radius`, `sun_angle`, `sky_strength`, `auto_exposure`, `adaptation_speed` | — | Not in the launcher today | Stay file-only and are written back unchanged |

What does not apply in the very next frame, by design:

- **Renderer (Çizici) and ray tracing on/off** rebuild the graphics device: about 3 s of black screen for Vulkan,
  0.4 s for OpenGL (§10). The level, the player and the game clock stay exactly as they were.
- **Eksik açılış diyaloğunu onar** applies the next time the opening scene plays (it only changes that scene).
- **Arayüz** (original or Enhanced UI) switches only while a menu is open, which is the only place it can be changed.
  With Gelişmiş the menus fill the screen (see "Enhanced UI menu canvas").
- **File-only keys** (`rt_debug`, `rt_max_height`, `rt_radius`, `sun_angle`, `sky_strength`, `auto_exposure`,
  `adaptation_speed`) were never in the launcher and still need a restart.
- **Installing an update** restarts the game on purpose, after asking when a level is loaded (§6).

`settings.ini` keeps the same file, keys and atomic writer (`settings.cpp`). Like the original menu rows, every
change is saved at once; display changes are saved only after "EVET" (the countdown or "HAYIR" puts them back).

The write runs on a background thread (`src/settings_saver.cpp`), with the same crash-safe steps (temporary file,
fsync, rename, directory fsync), so a slow or busy disk never stalls a frame; on a nearly full btrfs disk one
synchronous save took 2–25 s. Changes made while a write runs are coalesced: only the newest settings are written
next, so after "HAYIR" the reverted values are what ends up in the file. The game waits for the pending write
before a renderer rebuild, before an update restart and when it quits. `check_live_settings` slows every write to
800 ms and asserts that no frame waits for it (slowest frame 0.2 ms), that 40 quick changes become a few writes,
that the file then holds the newest settings, that a reverted display change stays reverted on disk, and that a
change made just before quitting is written.

### Start-up without a launcher

Today a bad saved value (for example an MSAA count a new GPU lacks, or Vulkan on a machine without it) makes
`pusu-game` exit with a message on stderr, and the launcher was the place to fix it. Without a launcher:

1. Malformed `settings.ini`: show an SDL message box with the error and two buttons, "Varsayılanlarla başlat"
   (keeps the bad file as `settings.ini.bad`) and "Çık".
2. Valid file the hardware cannot satisfy: start with the nearest working value for this session only (other
   renderer, MSAA off, ray tracing off), and show one plain line on the main menu, e.g. "Vulkan açılamadı, OpenGL
   ile başlatıldı." The file is not rewritten unless the player changes something. **(Owner decision 3.)**

Implemented in `src/game_main.cpp` (`open_renderer`, `open_window`, start of `main`): a bad file asks as above; a
saved display that is gone opens a plain window; a renderer that refuses the saved settings is opened again with
the settings limited to what the device reports (`fit_capabilities`), and if that fails the other renderer is
used. The note goes to the main menu. Test, self-test and `--chapter` runs keep failing loudly instead.

The Çizici row does not know beforehand whether the other renderer works: a switch is tried, and if the new
renderer cannot open, the old one stays and the status line says so.

## 4. Menus

### 4.1 Where the pages hang

The main menu and the pause menu are the same original page, `ana_sayfa` (Escape in play opens it with
OYUNA DEVAM; back is `#RESUME`). Its AYARLAR button opens `ayarlar_goruntu`. All AYARLAR pages share a left column
with six slots at y = 335 … 585; the original uses four (GÖRÜNTÜ, SES, KONTROLLER, ANA MENÜ) and leaves two empty.
The new pages fill exactly those two:

```
AYARLAR left column            right panel (original menu_panel, 619×436 at 330,183)
  GÖRÜNTÜ      (original)        original page, unchanged
  SES          (original)        + "Genel" volume row
  KONTROLLER   (original)        unchanged
  GELİŞMİŞ     (new, y 485)      tab row: Hazır · Ekran · Görüntü · Işık · Güneş · Oyun
  YENİ SÜRÜM   (new, y 535)      version, check, download, install
  ANA MENÜ     (original)
```

The original left-column buttons get the two new entries in all AYARLAR pages, so moving between pages is the
same everywhere. Nothing in the main menu itself changes.

Names: the big title font (`menu_ana_baslik_font`) only contains the letters the original titles use. The first
mock-up showed "GRAFİK" as "GRAİK", "GÜNCELLEME" as "GÜNELLEME" and "BAŞLAT" as "AŞLAT": F, C and B are missing. Letters are never
redrawn, so new title words use only original letters: **GELİŞMİŞ** (Advanced) and **YENİ SÜRÜM** (New version),
buttons **DENETLE**, **İNDİR**, **KUR VE AÇ**, **EVET**, **HAYIR**. The smaller row and section fonts have the full
Turkish alphabet.

### 4.2 Look and controls

New pages are written in the original page format (`page_add_button`, `page_add_list`, `control_set_*`), loaded by
the same `Interface::load_page` (`interface.cpp:184`) and drawn by the same code. They use only original art and
fonts: `menu_panel`, `menu_panel_small` row frames, `menu_alt_baslik_font` for section and tab labels,
`menu_secenekler` for rows and the help line at (10, 700), `menu_ana_baslik_font` for big buttons, the original
`< value >` lists, hover colours and click sound. Rows sit on the original 25-pixel grid (labels x 370, values x 760).

- Mouse: as in the original menus (click the left or right half of a value to step it; click a tab to open it;
  pointing at a row's label shows its help line).
- Keyboard: arrows move focus and change values, Enter activates, Escape goes back. Tabs: Q/E or Page Up/Down.
- Gamepad: d-pad as arrows, A activates, B back, LB/RB switch tabs (as the original menus, the left stick is not used).

### Enhanced UI menu canvas

With the Enhanced UI (its menu panorama present), every menu page is laid out on a canvas the size of the
drawable at the 4:3 menu's scale (`Interface::menu_canvas`, `src/interface.cpp`), instead of a 4:3 box with
scenery behind it. Controls are never scaled or stretched; they move as whole pieces
(`Interface::control_offset`):

- left of the panel column (authored x < 330: PUSU logo, ornament, left menu column, main menu, the update
  note, the help line) keeps its distance to the left edge;
- the panel column and everything right of it (panels, tabs, rows, prompts, load page, credits, YENİ SÜRÜM,
  "Sürüm 1.0") keeps its distance to the right edge, as in the 4:3 original (75 units each side);
- background scenery (`menu_background`, `menu_door_glow`) stays with the centred background picture.

On displays taller than 4:3 the authored height is centred. The cursor is drawn and hit-testing works on the
whole screen (`Interface::local_mouse`); hit areas follow the drawn positions. The Original UI keeps the
4:3 box and hides the cursor beside it, as the original game does.

In play, subtitles keep the original's left margin (10 units) and distance to the bottom from the screen's
edges instead of the 4:3 box. The other in-game text already follows the screen: the console lines
("Oyun kaydedildi...", pick-up notices) are drawn in screen pixels from the top left, the notification and
the health/inventory groups are anchored to their corners, the death prompt is centred, and the scope,
cinematic bars and fades cover the whole screen.

New pages are built in code (`src/live_settings.cpp`, `PageText`) in the original page format, converted from
UTF-8 to the fonts' CP1254 and added with `Interface::add_page_text`, so they cannot go missing. The original data
files are never edited. The original AYARLAR pages get the GELİŞMİŞ button through `page_extend`, the SES page a
"Genel" (overall volume) row, and the main menu one line for notes.

Rows that do not apply are drawn in the original disabled grey, and their help line says why (for example "Yalnız
Vulkan ile", "FSR açıkken kapalı"). Rows that rebuild the device say so in their help line.

### 4.3 Keep-these-settings prompt

After any change to display, window mode, resolution or refresh rate, the game applies it and opens a small page
in the style of the original exit confirmation: "Bu ekran ayarları kalsın mı?" with a 15-second countdown, EVET /
HAYIR. HAYIR, Escape, or the countdown running out restores the previous values. Only EVET saves them. The original
Ekran Boyutu row uses the same prompt.

### 4.4 Tabs of GELİŞMİŞ

| Tab | Rows |
| --- | --- |
| Hazır | Orijinal, Gelişmiş, Işın izlemeli (the launcher's three presets), graphics card line |
| Ekran | Çizici, Ekran, Pencere kipi, Çözünürlük, Dikey eşitleme, Görüş açısı; Ölçekleme: Çizim ölçeği, Zamansal ölçekleme, FSR ölçekleme, FSR kalitesi, FSR kare üretimi |
| Görüntü | Kenar yumuşatma, Doku süzme, Parıltı, Gelişmiş su, HDR ton eşleme, Pozlama (EV) |
| Işık | Işın izleme, Işık kalitesi, Işın gölgeleri, Karakter ve nesne gölgeleri, Işın yansımaları, Ortam örtmesi, Ortam örtmesi süzgeci, Dolaylı ışık, İkinci sekme, Dolaylı ışık süzgeci, Temas gölgeleri, Alan ışıkları, Namlu ve patlama ışığı |
| Güneş | Eklenen güneş ışığı, Yön, Yükseklik, Kırmızı, Yeşil, Mavi, Güç |
| Oyun | Arayüz (Orijinal / Gelişmiş), Fizikli cesetler, Oyun kolu, Kısa 'Kullan' basışlarını tut, Eksik açılış diyaloğunu onar |

The launcher's "Restore saved" has no counterpart: every change is already saved.

English names for the docs: Presets, Display, Image, Lighting, Sun, Game.

### 4.5 Mock-ups

Drawn by the real 0.2.1 game with its own art and fonts: each mock page temporarily replaced `menu_ana_sayfa.txt`
in a hard-linked scratch copy of the imported data (the original data is untouched). Local only, not published
(they contain the game's art): `.work/wt-settings/.work/mock/` — `ekran.png` (GELİŞMİŞ › Ekran), `isik.png`
(GELİŞMİŞ › Işık), `guncelleme.png` (YENİ SÜRÜM while downloading), `onay.png` (keep-settings prompt).
Generator: `.work/mock/make_pages.py`; capture: `.work/mock/capture.sh` (private KWin).

The real pages (step 2), drawn by the game itself through `--live-script` `menu` commands, at 1280×720 with the
original and the Enhanced UI, OpenGL and Vulkan: `.work/wt-settings/.work/menus/ui{0,1}-{opengl,vulkan}/*.png`
(local only, same reason).

## 5. Re-create paths (renderer switch, ray-tracing switch)

Both run only while the menu is open, between frames, at the top of the loop (before `game.update`). Game state,
tick, saves and replays are not touched: only GPU objects are rebuilt.

1. The screen stays black for the moment it takes (no loading picture: its name is drawn from the game's random
   sequence, which must not move).
2. Renderer switch: create a new SDL window of the other type with the same size, mode and display, then the new
   backend in it. Ray-tracing switch: same window; destroy the old Vulkan renderer first, then create the new one
   (two Vulkan devices on one surface are not allowed).
3. If creation fails: renderer switch keeps the old window and backend; ray-tracing switch creates the Vulkan
   renderer again with the old value. The menu row goes back and a plain line explains why
   ("Bu ekran kartı Vulkan ışın izlemeyi desteklemiyor.").
4. On success: re-prepare the current level and reflections in the new backend through the game's existing
   preparation callbacks (`game_scene.cpp:51` level, `game.cpp:612` scene), via one new `Game` method that calls
   them for the level already loaded. Then `apply_original_options`, resize, and continue.
5. The old window is destroyed last, so the screen never shows an empty desktop.

Code placement: `src/live_settings.{hpp,cpp}` holds the pages, the rows, validation and the rebuild request
(renderer, ray-query device or UI asset set). `game_main.cpp` executes it because it owns `Window` and
`RendererDispatch` (`RendererDispatch::rebuild`, `Window::swap`, the `rebuild_renderer` step in `game_loop`);
`Game::reprepare_renderer` (`game_menu.cpp`) prepares the loaded level again. The Enhanced UI switch also swaps the
asset set (`AssetStore::use_original_ui`) and reloads fonts and pages (`Interface::reload_ui`). The per-frame
window and renderer apply is wrapped: a change either refuses goes back to the last accepted settings with a
message instead of ending the game.

## 6. In-game update and restart

Implemented (step 3). The checks are the same as before (`src/updater.cpp`): GitHub "latest" stable release only,
fixed repository and asset name, exact size, GitHub's SHA256 digest, extraction of the verified AppImage without
running its installer, and the importer's `update_runtime` (activity lock, owned-file inventory, retained assets,
atomic publish).

Flow on the **YENİ SÜRÜM** page (AYARLAR, main menu or pause menu; `src/live_settings.cpp`, `src/update_client.cpp`):

1. **DENETLE** (check): worker thread, `latest_release()`. Shows installed and latest version. Manual only;
   nothing is contacted unless the player asks.
2. **İNDİR** (download): worker thread, `download_runtime()`: progress bar, size and SHA256 check, extraction to a
   private `/tmp/pusu-update-*` folder. The game stays playable meanwhile.
3. **KUR VE AÇ** (install and restart). With a level loaded the game asks first: "Oyun yeni sürümle yeniden
   başlayacak. Son kayıt noktasından sonraki ilerleme kaybolur. Devam edilsin mi?" EVET / HAYIR.
4. The game leaves its main loop normally (renderer, window and audio close in order) and replaces itself
   (`install_and_restart`) with the **new, verified** release's installer from the temporary folder:
   `pusu-installer --finish-update --destination ROOT --data … --settings … --workspace … --version TAG`.
   Replacing the process releases the game's activity lock (its descriptor is close-on-exec). The installer runs
   `update_runtime` (no window), removes the temporary folder and replaces itself with the installed new
   `bin/pusu-game --updated TAG`, which opens at the main menu with "Pusu 0.2.2 sürümüne güncellendi."
5. A failure during download (no network, interrupted download, wrong checksum, full disk) appears on the page
   in plain words, removes the partial download and changes nothing. A failure during step 4 (for example another
   Pusu window still running) leaves the installation unchanged; the installer starts the **old** game with
   `--update-failed …`, which shows "Güncelleme yapılmadı." and the reason on the main menu.
6. If the new game cannot be started after a committed install (very unlikely), the installer shows the error in
   a message box; the shortcut starts the new version.

The install step runs in the new release's installer, not in the game: `update_runtime` lives in the importer
library with the disc-import libraries (libarchive, GIO, msi, gcab). The game links only the download and
verification part (`pusu_updater`: curl, json-c, OpenSSL). The install logic that runs is always the new
release's, and it is the shape Windows needs (a running `.exe` cannot replace itself).

Only an owned installation updates itself: the game must run from a folder with `.pusu-native-owned`. The
installer, when started with an installation present (AppImage double-click, shortcut of a 0.2.1 install),
starts the **installed** game; if the installer itself is newer than the installed game, it first updates the
installation from itself, with a small progress window, and the game then shows the same "güncellendi" line.

Plain-words messages are chosen by `update_failure_text` from the technical error, which also goes to stderr.

Test hook: `PUSU_UPDATE_TEST_SERVER=http://127.0.0.1:PORT` makes the updater use a loopback server for metadata
(`/releases/latest`) and the asset (`/download/TAG/ASSET`). Only 127.0.0.1 is accepted; size and SHA256 checks
are unchanged.

OS-specific steps are in one small function each in `src/updater.cpp` (`replace_process`, `install_and_restart`)
and in the installer (`finish_update`, `open_game`), so the Windows port swaps only those:

| Step | Linux (now) | Windows ZIP (later) |
| --- | --- | --- |
| Release asset | `…-x86_64.AppImage`, tag `vX.Y.Z-linux` | Separate ZIP asset and tag suffix; `release_version` and `parse_release` take the platform suffix |
| Unpack | run the verified AppImage with `--appimage-extract` | unzip the verified ZIP in-process (no execution) |
| Hand over to the installer | `execv` of the unpacked `pusu-installer --finish-update` | `CreateProcess` of the unpacked `pusu-installer.exe --finish-update --wait-pid <old pid>`, then exit; it waits for the old process before touching files |
| Publish | `update_runtime` (stage + rename) | same staging; swap the install folder by rename once the old process is gone |
| Restart | `execv` of the installed `pusu-game` | `CreateProcess` of the installed `pusu-game.exe`, then exit |

## 7. `pusu-launcher` and desktop entries

Done (owner decision 2026-12-18): **`pusu-launcher` is removed**, with no pass-through program, together with its
GTK settings window, its artwork code and the SDL3 display list it used. The game starts straight into its own
menus. Only `pusu-installer` keeps GTK.

- New installs write menu and desktop entries that run `bin/pusu-game --data … --settings …`.
- `update_runtime` no longer needs or installs `bin/pusu-launcher`; updating a 0.2.1 installation removes it and
  rewrites that installation's menu entry and desktop copy (only entries exactly as 0.2.1 wrote them; edited or
  unrelated entries are left alone). Installations found through an old entry are still recognized.
- The installer's "Open launcher" button is now **Play Pusu**; on later starts it starts the installed game.
- Packaging: the AppImage carries `pusu-installer` and `pusu-game` (AppRun is still the installer);
  `check_installed.py` refuses an installation that still has the launcher; `license_bundle.py` and
  `public-provenance.json` list the two project executables.

What this means for players of 0.2.1: its built-in updater restarts into `bin/pusu-launcher`, which the new release
no longer has, so it refuses the update and nothing changes. **0.2.1 users download the new AppImage once and run
it**: it updates the installation in place and starts the game. From then on updates happen inside the game.

Draft release-notes text:

> **Settings are now inside the game.** Open AYARLAR › GELİŞMİŞ from the main menu or the pause menu; every
> change applies at once, including switching between OpenGL and Vulkan. The separate settings window is gone.
>
> **Updates are inside the game too.** AYARLAR › YENİ SÜRÜM checks, downloads, verifies and installs a new version
> and restarts the game with it.
>
> **0.2.1 users: download the new AppImage once and run it.** The 0.2.1 updater cannot install this version. The
> new AppImage updates your installation (saves, settings and imported game data stay) and starts the game.
> After this one manual update, new versions install from inside the game.

## 8. Phases and estimates

Re-estimated with the owner's decisions (launcher removed, ragdolls live).

| Phase | Work | Hours | State |
| --- | --- | --- | --- |
| A | Menu framework: page text in code, CP1254, GELİŞMİŞ nav entry, tab row, mouse/keyboard/gamepad navigation, help lines | 8 | done |
| B | Rows, validation, presets and lighting tiers, guarded apply | 7 | done |
| C | Display move, window mode and resolution lists, 15-second keep prompt (also for Ekran Boyutu) | 5 | done |
| D | Renderer switch and ray-query device rebuild, level re-prepare, rollback | 10 | done |
| E | Enhanced UI switch, gamepad on/off, start-up fallbacks, live ragdoll switch | 7 | done |
| F | In-game update page and restart (§6), launcher removal, installer/desktop/AppImage/packaging changes, GTK only for the installer | 11 | done |
| G | Checks and docs; final screenshots and the update check in step 3 | 8 | done |
| | **Total** | **56** | |

## 9. Owner decisions (2026-12-18)

1. `pusu-launcher` is removed (§7), with the one-time manual update for 0.2.1 users.
2. The Ekran Boyutu help keeps its first sentence; the second becomes "Değişiklik hemen uygulanır."
3. Saved settings that do not work: start with working settings and show a note (§3, "Start-up").
4. Ragdolls switch on and off mid-level (§3).
5. The Turkish labels stay as in §4.4.

## 10. Checks

- `check_live_settings` (ctest `live_settings`, no GPU): `settings.ini` round-trips every field, and each key
  alone through the text path; every launcher setting is changed by some row; the main menu and the pause menu
  reach GELİŞMİŞ by keyboard; tabs switch with E/Q and the shoulder buttons; every row is reachable by keyboard
  and changes the live settings with keyboard, gamepad and mouse in turn (or asks for a rebuild, or opens the
  keep prompt, which Escape answers No); the countdown reverts and EVET keeps and saves; unsupported values are
  refused; presets ask for the right renderer. On every page, SDL pointer events in a window 1/1.4 the size of
  the drawable (desktop scale 1.4), mapped as the game maps them, hover every tab, button, list and added row
  label where its text is drawn, and a click there opens the page, sends the action or steps the list: the
  Original UI on a 16:9 drawable, and the Enhanced UI canvas on 16:9, 21:9, 16:10 and 4:3 drawables, where the
  cursor is also drawn under the pointer at the left and right window edges and nothing is drawn off screen;
  subtitles start 10 units from the 4:3 box's left side (Original UI) or the screen's (Enhanced UI).
- `checks/menu_pointer.py` (GPU, real pointer): run through `checks/private_kwin.sh` (a private virtual KWin
  whose output has a real desktop scale, e.g. 1.4, proven before the run), it moves, clicks and types with
  KWin's fake-input protocol (`checks/fake_pointer.c`, built on the fly) in the running game and keeps the game's
  own frames: `--plan walk` hovers and clicks every kind of menu element (original lists and labels, left
  column, every tab, rows, keep prompt, YENİ SÜRÜM, the screen edges), `keys` walks by keyboard, `pad` walks by
  gamepad (an SDL virtual gamepad pressed by the live-script command `pad BUTTON down|up`, which reaches the
  game through the same event queue and `Gamepad` as a real pad), `pages`
  captures every menu page with the pointer parked, `hud` two gameplay frames. The pointer mapping is measured
  from the drawn cursor (`result.json`).
- `check_ragdoll_switch` (ctest `ragdoll_switch`, no GPU): off keeps a falling body exactly still; on keeps a body
  that finished dying while off in its last frame and lets a still-dying one fall; game state equals the same fight
  with ragdolls left on.
- `checks/live_settings.py` (GPU, private KWin): for 48 cases covering every setting, a run that changes the
  setting live at frame 150 is compared at frame 240 with a fresh start that had the setting from the beginning:
  game state (save files, except the real-time audio playback positions) must be identical and the frame within
  the noise of two fresh starts or of one frame to the next. Both runs restart the temporal filters at frame 150
  (a live change does that itself): without it the fresh start has 240 frames of accumulated ray-traced lighting
  against 90 and differs by about 1.2 grey levels on average, although the setting itself is applied the same.
  `vk_to_opengl`, `gl_to_vulkan`, `vk_rays_on` and `rt_off` are the live renderer and device switches.

Results (2026-12-18, AMD Radeon RX 7900 XTX, RADV, 640×360): all 48 cases have identical game state. 47 frames
match a fresh start exactly (difference 0.000); with frame generation (`vk_fsr_frames`) the captured frame is
sometimes a generated one, so that case is measured against its own second fresh start. Two fresh starts are
bit-identical in every group. Found and fixed on the way: ray-traced bounce light with ambient occlusion off but
its filter on crashed the Vulkan renderer (`needs_receiver`), from a fresh start as well as live.

Known: in one of about 25 test runs the game closed by itself (exit code 0) right after a live OpenGL → Vulkan
switch; it did not happen again in the 20 switches right after it nor in the 29 OpenGL → Vulkan switches of the step 4
runs, which all reached their last scripted frame. The live script logs quit and close events to catch it.

### Step 4 proof (2026-12-18, AMD Radeon RX 7900 XTX, RADV / radeonsi, private KWin)

Scripts: `.work/step4.sh`, `.work/step4c.sh`, `.work/step4d.sh` in the worktree (they use the live script's
`set`, `press`, `memory` and `shot` commands; every `set` prints "Live switch …" with the time to the first new
frame, the average/median/slowest frame time of the 60 frames after it, and the process's GPU memory from
`/proc/self/fdinfo`).

Time to apply a change, 1920×1080, Vulkan with ray tracing, vsync off (two runs, both shown):

| Change | Before: restart the game (launcher) | Now: live, first new frame after |
| --- | --- | --- |
| Vulkan → OpenGL | 0.69 s to the first OpenGL frame of the level | 0.38 s |
| OpenGL → Vulkan | 6.8 s to the first Vulkan frame of the level | 3.07 / 3.11 s |
| Resolution 1920×1080 ↔ 2560×1440 | same as the renderer's restart | 19–21 ms |
| Ray tracing off / on (Vulkan device rebuilt) | 6.8 s | 3.03–3.11 s |
| FSR upscaling + frame generation on / off | 6.8 s | 0.25 s on, 18–48 ms off |

The restart column is process start to the first level frame only (`--chapter 2`), so the launcher's own window and
the clicks were extra. Frame times before and after a switch are the same (median 8.8–9.1 ms before and after
renderer, resolution and ray-tracing switches; the averages after include the switch frame itself). With FSR frame
generation on, a frame takes 65 ms whether it was switched on live or set from the start (fresh start: 65.4 ms,
upscaling alone 14.2 ms, FSR off 7.3 ms), and video memory is 2.6 GB either way (2614 MiB live, 2594 MiB fresh):
this is the frame-generation path itself, not the live switch (`.work/step4/fresh-*`).

Vulkan validation across live switches (`VK_LOADER_DEBUG=layer VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation`,
1280×720, ray tracing on): ray tracing off/on, resolution there and back, FSR + frame generation on/off, MSAA 4/0,
render scale 70/100, water quality, Vulkan → OpenGL → Vulkan, then a settings page. The loader log shows
`adding layers "VK_LAYER_KHRONOS_validation"` for every Vulkan instance (29 lines); `VUID-`/`Validation Error`
count: **0**.

Memory over 52 live renderer/resolution switches (13 rounds of Vulkan → OpenGL → bigger window → Vulkan →
original window, measured back in the start state after each round): video memory 395 MiB after every round
(370 MiB in 2 rounds), GTT 17 MiB throughout — **no GPU memory growth**. Game state after the 52 switches equals a
run of the same length without switches (save files identical apart from the content hash and the real-time audio
playback positions, as in the 48-case check). Resident (CPU) memory grows by about 4 MiB per OpenGL ↔ Vulkan round
trip; 26 resolution switches alone and 26 Vulkan device rebuilds (ray tracing) alone leave it flat. A bare
SDL + Mesa program that only creates and destroys OpenGL contexts also grows (about 1 MiB per round, levelling off),
so at least part of it is the OpenGL driver; it is not fully explained.

Menus at 3840×2160 (Original and Enhanced UI × OpenGL and Vulkan): `.work/step4/menus/ui{0,1}-{opengl,vulkan}/`.
Main-menu update notes at 1280×720, 1920×1080 and 3840×2160: `.work/step4/notes/` (under the menu picture, clear
of every menu item). Update flow screenshots: `.work/update-e2e/{update,bad-checksum,in-use,legacy}/`.

Run the GPU check:

```
/usr/bin/flock -o /mnt/1st4TB/Projects/openunderworld-work/gui-ctest.lock \
  /usr/bin/flock -o /mnt/1st4TB/Projects/openunderworld-work/ou-gui-ctest.lock \
  /mnt/1st4TB/Projects/openunderworld-work/heavy.sh -m 8G env HOME="$HOME" PATH="$PATH" \
  XDG_RUNTIME_DIR="/run/user/$(id -u)" bash .work/gui.sh \
  python3 checks/live_settings.py build/bin/pusu-game .work/native-import OUT
```

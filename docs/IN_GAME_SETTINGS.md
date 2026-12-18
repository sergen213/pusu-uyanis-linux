# In-game settings and updates

Status: design (step 1). Nothing below is implemented yet.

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
| Ragdolls `ragdolls` | next load | Ragdoll world is built at level load (`game_ragdoll.cpp:42`) | Menu help says "Bir sonraki yüklemede etkinleşir". Live on/off only if Ragdoll3 offers a safe hook |
| Volumes `master_volume`, `sfx_volume`, `music_volume` | live now | `Media::apply_settings` | Master gets a new "Genel" row on the SES page |
| Restore opening dialogue `restore_opening_dialogue` | live now | Read when the opening script runs | Applies the next time that scene plays |
| File-only keys `rt_debug`, `rt_max_height`, `rt_radius`, `sun_angle`, `sky_strength`, `auto_exposure`, `adaptation_speed` | — | Not in the launcher today | Stay file-only and are written back unchanged |

`settings.ini` keeps the same file, keys and atomic writer (`settings.cpp`). The menu writes when a page is left or
the menu closes (not on every arrow press), and display changes only after "EVET" (or the timeout reverting them).

### Start-up without a launcher

Today a bad saved value (for example an MSAA count a new GPU lacks, or Vulkan on a machine without it) makes
`pusu-game` exit with a message on stderr, and the launcher was the place to fix it. Without a launcher:

1. Malformed `settings.ini`: show an SDL message box with the error and two buttons, "Varsayılanlarla başlat"
   (keeps the bad file as `settings.ini.bad`) and "Çık".
2. Valid file the hardware cannot satisfy: start with the nearest working value for this session only (other
   renderer, MSAA off, ray tracing off), and show one plain line on the main menu, e.g. "Vulkan açılamadı, OpenGL
   ile başlatıldı." The file is not rewritten unless the player changes something. **(Owner decision 3.)**

The launcher learned what the other backend supports by running `pusu-game --capabilities`. The game does the same
once, in a background thread at boot, so the Çizici row can show which renderer works before a switch is tried.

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

- Mouse: as now (click a row or its arrows; wheel on a list).
- Keyboard: arrows move focus and change values, Enter activates, Escape goes back. Tabs: Q/E or Page Up/Down.
- Gamepad: d-pad/left stick as arrows, A activates, B back, LB/RB switch tabs.

New pages ship as text files in the repository (UTF-8, converted to the game's CP1254 encoding at build time) and
are embedded in the binary, so they cannot go missing. The original data files are never edited.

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
| Hazır | Hazır ayar (Orijinal / Gelişmiş / Işın İzlemeli / Özel), Kaydedilene dön, graphics card line |
| Ekran | Çizici, Ekran, Pencere kipi, Çözünürlük, Dikey eşitleme, Görüş açısı; Ölçekleme: Çizim ölçeği, Zamansal ölçekleme, FSR ölçekleme, FSR kalitesi, FSR kare üretimi |
| Görüntü | Kenar yumuşatma, Doku süzme, Parıltı, Gelişmiş su, HDR ton eşleme, Pozlama (EV) |
| Işık | Işın izleme, Işık kalitesi, Işın gölgeleri, Karakter ve nesne gölgeleri, Işın yansımaları, Ortam örtmesi, Ortam örtmesi süzgeci, Dolaylı ışık, İkinci sekme, Dolaylı ışık süzgeci, Temas gölgeleri, Alan ışıkları, Namlu ve patlama ışığı |
| Güneş | Eklenen güneş ışığı, Yön, Yükseklik, Kırmızı, Yeşil, Mavi, Güç |
| Oyun | Arayüz (Orijinal / Gelişmiş), Fizik cesetler, Oyun kolu, Kısa "Kullan" basışlarını tut, Eksik açılış diyaloğunu onar |

English names for the docs: Presets, Display, Image, Lighting, Sun, Game.

### 4.5 Mock-ups

Drawn by the real 0.2.1 game with its own art and fonts: each mock page temporarily replaced `menu_ana_sayfa.txt`
in a hard-linked scratch copy of the imported data (the original data is untouched). Local only, not published
(they contain the game's art): `.work/wt-settings/.work/mock/` — `ekran.png` (GELİŞMİŞ › Ekran), `isik.png`
(GELİŞMİŞ › Işık), `guncelleme.png` (YENİ SÜRÜM while downloading), `onay.png` (keep-settings prompt).
Generator: `.work/mock/make_pages.py`; capture: `.work/mock/capture.sh` (private KWin).

## 5. Re-create paths (renderer switch, ray-tracing switch)

Both run only while the menu is open, between frames, at the top of the loop (before `game.update`). Game state,
tick, saves and replays are not touched: only GPU objects are rebuilt.

1. Show the original loading screen (`render_loading`).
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

Code placement: a new `src/live_settings.{hpp,cpp}` holds the menu model, the mapping, validation and the request
flags ("swap renderer", "rebuild device", "move display", "gamepad on/off", "reload UI pack"). `game_main.cpp`
executes the requests because it owns `Window` and `RendererDispatch`; that is one marked hook block near the
existing per-frame apply lines, plus a `RendererDispatch` rebuild method. `renderer.apply_settings` gets wrapped so
an unexpected exception reverts to the last good settings and shows a message instead of quitting.

## 6. In-game update and restart

Same checks as today (`src/updater.cpp`): GitHub "latest" stable release only, fixed repository and asset name,
exact size, GitHub's SHA256 digest, extraction of the verified AppImage without running its installer, and the
importer's `update_runtime` (activity lock, owned-file inventory, retained assets, atomic publish).

Flow on the YENİ SÜRÜM page:

1. **DENETLE** (check): background thread, `latest_release()`. Shows installed and latest version. Manual only,
   as today; nothing is contacted unless the player asks.
2. **İNDİR** (download): background thread, `download_runtime()`: download with a progress bar, size and SHA256
   check, extract to a private temporary folder. The game stays fully playable meanwhile.
3. **KUR VE AÇ** (install and restart): only from the menu. If a level is loaded, ask first: "Oyun yeniden
   başlayacak. Son kayıt noktasından sonraki ilerleme kaybolur. Devam edilsin mi?" EVET / HAYIR.
4. The game saves settings, leaves the main loop normally (renderer, window and audio are closed in order) and
   replaces itself with the **new, verified** version's installer from the temporary folder:
   `pusu-installer --finish-update --destination ROOT --data … --settings …`. Replacing the process releases the
   game's activity lock (its descriptor is close-on-exec). The installer runs `update_runtime` (no GTK window in
   this mode) and replaces itself with the installed new `bin/pusu-game`, which opens at the main menu with one
   line: "0.3.0 sürümüne güncellendi." The installer removes the temporary folder.
5. Failure before the install is committed (no network, wrong checksum, another Pusu window still open, disk
   full): the old version is untouched. Before step 4 the message simply appears on the page. During step 4 the
   installer starts the **old** installed game with `--update-failed "…"`, which shows the reason on the main
   menu in plain words, e.g. "Güncelleme yapılmadı: başka bir Pusu penceresi açık. Onu kapatıp tekrar deneyin."
6. Failure after commit but before the restart (very unlikely): a message box says the update is installed and
   to start the game from its shortcut.

Why the install step runs in the new installer and not in the game: `update_runtime` lives in the importer
library, which pulls in the disc-import libraries (libarchive, GIO, msi, gcab). The game links only the download
and verification part of `updater.cpp` (curl, json-c, OpenSSL), so its dependencies do not grow. It also means
the install logic that runs is always the new release's, and it is the same shape Windows needs (a running
`.exe` cannot replace itself).

Which installation is updated: the recorded installation (`find_installation`), not the folder the running binary
came from. That also makes updating work when the game was started from the AppImage, which today fails because
the AppImage's own folder is read-only.

OS-specific steps are kept in one small function each (`platform::start_process`, `platform::replace_process`,
`platform::install_and_restart`), so the Windows port swaps only those:

| Step | Linux (now) | Windows ZIP (later) |
| --- | --- | --- |
| Release asset | `…-x86_64.AppImage`, tag `vX.Y.Z-linux` | Separate ZIP asset and tag suffix; `release_version` and `parse_release` take the platform suffix |
| Unpack | run the verified AppImage with `--appimage-extract` | unzip the verified ZIP in-process (no execution) |
| Hand over to the installer | `execv` of the unpacked `pusu-installer --finish-update` | `CreateProcess` of the unpacked `pusu-installer.exe --finish-update --wait-pid <old pid>`, then exit; it waits for the old process before touching files (a running `.exe` and its folder cannot be replaced) |
| Publish | `update_runtime` (stage + rename) | same staging; swap the install folder by rename once the old process is gone |
| Restart | `execv` of the installed `pusu-game` | `CreateProcess` of the installed `pusu-game.exe`, then exit |

## 7. `pusu-launcher` and desktop entries

Recommendation: **keep `pusu-launcher` as a thin shim for now**, no GTK, about 30 lines: it starts
`pusu-game` next to it with the same `--data`/`--settings` and passes `--version`.

Why it cannot simply be deleted yet:

- Release 0.2.1's updater requires `bin/pusu-launcher` in the new release (`updater.cpp:337`,
  `importer.cpp:1262`, `:1286`) and restarts into it (`updater.cpp:348-358`). Without the file, every
  0.2.1 user's update to the next version fails.
- Existing desktop and menu entries run `bin/pusu-launcher` (`importer.cpp:981-985`).

Changes around it: new installs write `Exec=…/bin/pusu-game --data … --settings …` (Comment becomes
"Pusu: Uyanış"); the installer, when a game is already installed, starts `pusu-game` instead of the launcher
(`installer_main.cpp:29`); `update_runtime` stops requiring `pusu-launcher` and keeps copying it while it exists.
The shim can be removed once no supported release needs it (two releases later, owner's call).

GTK after the change: only `pusu-installer` links GTK. `pusu-game` never did; `pusu-launcher` loses it with
`launcher_art.cpp`. The GTK launcher's checks (`checks/launcher_presets.py`) move to an in-game preset check.

## 8. Phases and estimates

| Phase | Work | Hours |
| --- | --- | --- |
| A | Menu framework: embedded page files, CP1254 conversion, GELİŞMİŞ/YENİ SÜRÜM nav entries, tab row, mouse/keyboard/gamepad navigation, help lines, write on page exit | 8 |
| B | Menu model + mapping + validation for all live-now settings; presets and lighting tiers ported from the launcher; capability probe at boot; guarded `apply_settings` | 7 |
| C | Display: display move, window-mode list, resolution list, 15-second keep prompt (also for the original Ekran Boyutu) | 5 |
| D | Renderer switch and ray-tracing device re-create with level re-prepare and rollback | 10 |
| E | Enhanced UI live switch, gamepad on/off, FOV refresh hook, safe start-up fallbacks | 5 |
| F | In-game update page, worker thread and progress, installer `--finish-update` mode, restart + failure return, split of `updater` from the importer library, launcher shim, installer and desktop-entry changes, GTK removal from the launcher | 10 |
| G | Checks (menu mapping unit check, preset check, private-KWin smoke for each re-create path and for a local fake update), docs, final screenshots | 8 |
| | **Total** | **53** |

## 9. Decisions for the owner

1. `pusu-launcher`: keep as a GTK-free shim (recommended, needed for 0.2.1 users to update) or remove now.
2. The original Ekran Boyutu help line ends "Değişikliklerin etkin hale gelmesi için, oyundan çıkıp tekrar
   girmelisiniz." That is no longer true. Keep the original wording, or replace only that sentence with
   "Değişiklik hemen uygulanır." (recommended).
3. When the saved settings do not work on this computer: start with a working fallback and show a note
   (recommended), or stop with an error message as today.
4. Ragdoll switch applies from the next load (recommended for now), or ask Ragdoll3 for a live on/off.
5. The Turkish labels in §4.4 are proposals in the game's style; please read them once.

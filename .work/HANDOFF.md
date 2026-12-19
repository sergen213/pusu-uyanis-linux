# agent/load-flicker handoff (worktree .work/wt-loadflicker, base int/batch3 67f0b61)

Owner: "there is a flickering during the loading".

## Step 1 (done): reproduce + cause. No behaviour changed.

### Capture
Diagnostic (commits fbe8e59, 4f0067d; remove in the fix step): `PUSU_PRESENT_DUMP=<file>` writes a 160x90 thumbnail
of EVERY image handed to the window system: Vulkan copies the exact image composed into the swapchain inside the
same command buffer (record_present_dump in renderer_vulkan_quality.cpp, read when the frame slot retires, no stall),
OpenGL blits the back buffer just before SDL_GL_SwapWindow (RendererDispatch::dump_gl). With PUSU_LOADING_LOG the
trace gets `dump record/dump seq=N kind=loading|native|generated luma=..`, `present direct|paced|gl ... seq=N`
(paced = frame-generation pacing thread) and `swapchain create`. Also back: F10 + PUSU_LOADING_QUEUE (script
load_level / checkpoint_load call, same as death+Enter).

Harness `.work/lf/`: batch.sh SLOTS LIST (RAM/VRAM gate, heavy.sh -m 8G, own KWin `pusu-loadflicker-*`, 180 s cap,
pusu-gpu-runs.log start/end + sync -d, leftover kill), session.sh scenarios newgame/continue/slot/retry/chapter/
death/now, analyze.py RUNS [--sheet DIR] (flicker = image whose luma or pixels differ sharply from both neighbours
while the neighbours agree), lf_cad.py (present gaps per load), lf_black.py. KWin `--width 2743 --height 1543
--scale 1.4` = the owner's 3840x2160 at 140% (`--width 3840` gives a 5376x3024 output). Runs + dumps:
~/.cache/pusu-loadflicker/runs (2.9 GB), owner saves copied (never written).

### Matrix m1 (22 runs, all rc 0): Vulkan owner settings (3840x2160 borderless, FSR performance + FG, RT, vsync),
Vulkan no FG, Vulkan no FSR, OpenGL x new game, OYUNA DEVAM, OYUN YÜKLE slot, retry (death+Enter call), chapter
change (script load_level surlar_2); plus a REAL death + Enter (Vulkan FG) and OYUNA DEVAM on the owner's current
saves (surlar_4_0).
- 15,050 presented images, 333 of them loading pictures: **0 flicker frames from any load path or config**. Every
  load is: last game/menu frame -> the same picture N times (bar grows) -> first game frame. No black, stale, game
  or generated image is presented between loading pictures; the FG pacing thread presents nothing during loads.
  Only hit with loose thresholds: a 1-frame red take_hit overlay (enemy shot the idle player) right before a load.
- Strips: .work/ev/m1-*-load*.png, numbers .work/ev/m1-analysis.txt, gaps .work/ev/m1-cadence.txt.

### Cause (the flicker is in the display, not in the images)
- Only presenter during a load: LoadingContext::present (src/game_main.cpp), called at progress steps only.
  Between steps the main thread blocks without presenting: Vulkan level_preparer -> prepare_level_resources
  between 0.5 and 0.6 (2.6-5.7 s), scene_preparer renderer.prepare (texture admission) + cube between 0.9 and 1.0
  (2.3-6.8 s); bursts of 3-4 pictures 3-20 ms apart around them. OpenGL gaps 0.3-0.8 s.
- Owner's display (read-only queries): monitor M27P6, 3840x2160 @160 Hz, EDID VRR range 48-160 Hz, KWin 6.8.4
  Adaptive Sync "automatic". KWin automatic = VRR on whenever the active window is fullscreen
  (Window::wantsAdaptiveSync -> rules()->checkAdaptiveSync(isFullScreen())); the game uses
  SDL_WINDOW_FULLSCREEN_DESKTOP, so VRR is on in the game. During a load the refresh drops from 160 Hz (menu/game)
  to bursts and multi-second gaps far below the 48 Hz floor; VRR panels change brightness with the refresh
  interval, which shows as flicker on a bright still picture. [INFERENCE: the panel itself can't be observed here;
  the private KWin output has no VRR.] Before batch3, save loads showed black (flicker invisible on black).
- Owner check that would confirm it in 1 minute: Display settings -> Adaptive sync: Never, load a save.
  CONFIRMED by the owner (Main, 2026-12-19): with Adaptive sync "Never" the loading flicker is gone.

### For step 2
Keep presenting the current loading picture at a steady rate (>= the VRR floor, ideally the refresh rate) during
the whole load, including inside the long blocking steps (prepare_level_resources, texture admission, cube capture),
without changing load order, game time or saves. Presentation only, so original parity is unaffected.

## Step 2 (done): fix (commits 2f2d8e0, 9db0bd9, 2c..., 6ce13bc; see git log 132d0c0..HEAD)
One presentation keepalive shared by loads and play (LightFlicker builds the gameplay policy on it):
- API: `RendererDispatch::set_present_keepalive(ns max_gap)` (+ `VulkanRenderer::set_present_keepalive`),
  `RendererDispatch::display_refresh_hz()`, `keep_presented_copy(bool)` (OpenGL only). Value is taken at
  composition: set it before `renderer.render()`. Main-loop hook line (game_main.cpp, before render):
  `renderer.set_present_keepalive(std::chrono::nanoseconds{0});` = gameplay policy slot for LightFlicker.
- Vulkan (renderer_vulkan.cpp/_private.hpp, comment block "Presentation keepalive"): record_output_to_swapchain
  copies each composed non-interpolated image into hold.image when keepalive>0; a thread re-presents that copy
  whenever no presentation (main, FG pacer, itself) follows within max_gap (note_present moves the deadline).
  Runs beside the next frame (no pause at begin_frame); swap image state handed back under queue_mutex; no repeat
  while an FG paced present is pending; main's acquire polls while the keepalive runs. Swapchain gets
  TRANSFER_SRC|DST usage when supported (else no keepalive).
- OpenGL (game_main.cpp GlLoadingHold): a second shared context swaps the copy from its own thread; the game's
  context is parked on a hidden 1x1 window meanwhile (SDL surfaceless MakeCurrent left GL unusable: cube capture
  threw "framebuffer incomplete (status 0)"); swap interval 0 + clock pacing (vsync pacing followed KWin's frame
  callbacks late); glFinish before taking the window back; swap interval restored on pause (SDL has one interval).
- Loading (LoadingContext): keepalive = half a refresh (1/(2*hz)); at progress 0 the frame on screen is held
  first (hold_frame) while the picture's textures decode (prepare_loading), then render_loading; private `_`
  checkpoints hold the last game frame (Vulkan: output_target re-composed; OpenGL: copy kept when a load is queued).
- Game logic, load order, saves untouched (presentation only).
- Check: checks/loading_flicker.py (ctest loading_flicker_{vulkan,opengl}, run only with PUSU_GPU_CHECKS=1 and
  PUSU_ASSET_ROOT): starts chapter 1 in a private KWin, counts gaps > 1/48 s between presentations while the
  loading picture is up. 67f0b61: fails (Vulkan gaps 3189/3265 ms, OpenGL 117-383 ms); fix: see report.

### Results
- Matrix m3 (27 runs, 60 Hz private KWins, 3 in parallel) and m4 (27 runs at 160 Hz, 2 in parallel):
  62k presented images, 960 loading images, 0 flicker frames (content), all rc 0.
- Alone (a2, 14 runs at 160 Hz like the owner, one at a time; other agents' GPU runs still active): 21 loads,
  14 with max gap <= 20.8 ms (Vulkan 12-13 ms, OpenGL 4-8 ms); outliers 23-57 ms: a2-chapter-vkfg 44-57 ms
  periodic while Ragdoll4 traced runs used the GPU; single 25-40 ms gaps while the load itself runs GPU-heavy
  steps (GL cube capture, Vulkan uploads) on the same GPU. Before: 2.3-6.8 s (Vulkan), 0.3-0.8 s (OpenGL).
- Parallel runs at 60 Hz show 21-25 ms cadence when the private KWins themselves composite slower than 60 Hz.
- Outside loads (stalls.py): menu median 6.3 ms at 160 Hz, no stalls; cutscene starts max 30 ms (GL) / 82 ms
  (Vulkan); gameplay hitches 300-640 ms: lazy texture admission on first use (take_hit_all.tga on the first hit,
  389 ms), GL 305-526 ms hitches. These need a gameplay keepalive (LightFlicker's policy; a 20 ms floor guard
  covers CPU hitches). F10-queued private load on GL: 638 ms (queue and dispatch in one update; the script
  checkpoint_load path queues one update earlier, so its frame is copied).
- Tools: .work/lf/{gaps.py,stalls.py,analyze.py,batch.sh} (KHZ=160 adds a 160 Hz mode to the private KWin).

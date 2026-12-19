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

## Step 2: fix (git log 132d0c0..HEAD)
Owner confirmed the cause (Adaptive sync "Never" removes the flicker). Fix = one presentation keepalive shared by
loads and play; LightFlicker (agent/light-flicker) builds the gameplay policy on it.
- API: `RendererDispatch::set_present_keepalive(ns max_gap)` (+ `VulkanRenderer::set_present_keepalive`),
  `display_refresh_hz()`, `keep_presented_copy(bool)` (OpenGL). Value taken at composition: set before
  `renderer.render()`. Main-loop hook (game_main.cpp, before render): `renderer.set_present_keepalive(0)` =
  LightFlicker's gameplay slot.
- Vulkan (comment block "Presentation keepalive" in renderer_vulkan_private.hpp): record_output_to_swapchain copies
  each composed non-generated image into hold.image when keepalive>0; a thread presents that copy again whenever no
  presentation follows within max_gap. Repeats run on a presentable COMPUTE queue (RADV family 1) so long graphics
  work never delays them; swapchain + hold.image CONCURRENT; timelines hold_copied/hold_read order the copies;
  deadlines dated from the GPU completion of the presented image; acquires take swapchain_mutex (not queue_mutex:
  the thread's acquire polling made a cold-cache cube capture take 140 s); vkDeviceWaitIdle takes queue_mutex +
  hold_queue_mutex; one extra swapchain image. No repeat while an FG paced present is pending.
  LIMIT: presents display in call order, so the thread cannot repeat once a newer present is queued (GPU-bound
  play). Gameplay doubling = repeats queued inside present() and paced (LightFlicker, agreed).
- OpenGL (GlLoadingHold in game_main.cpp): second shared context swaps the copy from its own thread; the game's
  context is parked on a hidden 1x1 window (SDL surfaceless MakeCurrent left GL unusable: "framebuffer incomplete
  (status 0)"); swap interval 0 + clock pacing; glFinish before taking the window back; swap interval restored.
- Loading (LoadingContext): keepalive = 1 refresh (half a refresh filled the FIFO and starved the next acquire); at
  progress 0 the frame on screen is held (hold_frame) while the picture's textures decode (prepare_loading); private
  `_` checkpoints hold the last game frame (Vulkan re-composes output_target; OpenGL copy kept when a load is queued).
- Game logic, load order, saves untouched (presentation only).
- Check: checks/loading_flicker.py, ctest loading_flicker_{vulkan,opengl} (only with PUSU_GPU_CHECKS=1 +
  PUSU_ASSET_ROOT): chapter 1 in a private KWin, flicker frames = gaps > 1/48 s while the picture is up (display
  times from "shown" lines when traced, else present calls, else progress steps). 67f0b61: FAIL (Vulkan 3.3/4.0 s
  gaps, OpenGL 117-383 ms). Fix: PASS (Vulkan 18.5-20.4 ms, OpenGL 17 ms at the check's 60 Hz output).

### Results (final build 2fffaa6)
- Play fps vs 67f0b61 (LightFlicker recipe: Mahzen Kayit_3, 1920x1080, private KWin 160 Hz, rt_quality 3, 8 samples,
  8 s still, frame log, run alone; harness .work/lf/lfp): no FSR 52.0/s p50 19.2 ms vs 52.2/s p50 19.2 ms;
  FG 50.4/s vs 48.3/s. Regression found and removed: the extra swapchain image (76a7104) made play 31.5/s.
  Keepalive is off in play (no copies, no repeats); loads follow set_present_rate_cap (LightFlicker's frame cap).
- Content (m6, 27 load-path runs + 3 validation, up to 12 in parallel): 32.7k presented images, 554 loading
  pictures, 0 flicker frames; Vulkan validation: layer loaded, 0 VUID/Validation errors (1.2-1.6k repeats each).
- Load present intervals, alone, 160 Hz output, traces on tmpfs: Vulkan first loads max 7-8 ms (call times);
  in-game loads one 23-35 ms call gap at the start (held last frame waits behind the last game frame's GPU work).
  With LightFlicker's present_wait "shown" tracing (display feedback of the virtual KWin): 19/39 loads <= 20.8 ms,
  the rest mostly 21-26 ms, worst 58 ms (GL, call times); long runs at ~21-28 ms follow the private KWin's own
  repaint rate under machine load. Before: 2.3-6.8 s (Vulkan), 0.3-0.8 s (OpenGL).
- checks/loading_flicker.py: 67f0b61 FAIL (Vulkan gaps 3.3/4.0 s, OpenGL 117-383 ms); fix PASS (Vulkan 19.2 ms,
  OpenGL 17.3 ms longest gap at its 60 Hz output). ctest 35/35, spirv-val 19/19, check_packaging rc 0.
- Measurement traps: PUSU_LOADING_LOG on disk stalls the tracing thread ~70 ms on other threads' fsyncs (use
  /dev/shm); call times are not display times in GPU-bound play.
- Outside loads: menu no stalls; gameplay hitches 300-640 ms from lazy texture admission (first hit overlay) and
  GL hitches (not addressed: play is LightFlicker's frame cap).
- Tools: .work/lf/{batch.sh (KHZ=160, TRACE_DIR=, TIMING=), gaps.py (prefers shown lines), stalls.py, analyze.py, lfp/}.

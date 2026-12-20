# Native engine progress

The original game media stays on the player's machine. These results describe selected scenarios on Linux with a Radeon RX 7900 XTX and Mesa RADV. Full campaign completion and retail equivalence remain unverified.

## What changed

- **0.3.0** moves the settings into the game (AYARLAR, with tabs and a full-width menu) and adds a Windows version (setup wizard, disc import, in-game updates). Enemies fall as ragdolls, the camera follows more smoothly, and the death screen works as in the original. Loading screens no longer flicker on adaptive-sync monitors, saving no longer pauses the game, and a frame cap (Kare sınırı) keeps play steady. Shooting no longer freezes the game: muzzle flashes, debris, shells, magazines, sounds and explosions are loaded with the level instead of the first time they appear. Water gets finer ripples and foamier splashes, and frame generation uses less video memory. 0.2.1 users: download the new AppImage once and run it; later updates install from inside the game.

- **0.2.1** fixes water, dying enemies and footsteps. Canal water no longer resets its ripples about every 1.3 seconds, and still water no longer shimmers on its own ([water](WATER.md)). Enemies become [ragdoll bodies](RAGDOLLS.md) the moment they die: they no longer fly off steep ground, and the part that is hit reacts. A head shot snaps the head back, a calf hit buckles the knee, a chest hit staggers the body and a barrel blast throws it. Footsteps now play the sound of the surface underfoot, walking through water leaves rings, and the sound of a body falling plays. Unlike the original, which played enemy steps at full volume, enemy steps come from the enemy's feet and get quieter with distance. Use `--setup` to replace an earlier installation.

- **0.2.0** makes ray-traced lighting visible on the launcher's Ray-Traced preset: character and object shadows, the level's own lamps and sun, muzzle-flash and explosion lights, bounce light and glass reflections. It also removes the black stripes on walls and floors and the bands along window edges. Dead enemies fall as [ragdoll bodies](RAGDOLLS.md), the Sur İçi opening camera no longer starts inside the wall ([cutscene parity](CUTSCENE_PARITY.md)), Vulkan draws [Enhanced water](WATER.md), and the launcher and installer use the game's own look with artwork from your imported data. Use `--setup` to replace an earlier installation.

- **0.1.13** fixes startup on systems without `libmsi-1.0.so.0` and other Ubuntu-specific library versions. The installer carries its own disc readers and installs the launcher and game with their matching media libraries. Use `--setup` to replace an earlier installation.

- **0.1.12** speeds up Vulkan ray tracing without reducing resolution, samples or bounces. At 4K output, Quality rose from 24.5 to 37.1 FPS in the chapter 2 walk without the virtual sun. All 136 comparison images matched 0.1.11 byte for byte. See [GPU times with and without the virtual sun](GPU_PERFORMANCE.md#gpu-time-in-0112).

- **0.1.11** improves frame rates on CPU-limited Vulkan systems. In the chapter 2 walk at 4K output, Performance and Balanced both went from about 91 to 101 FPS. Quality stayed near 24.5 FPS. See [frame times and test conditions](GPU_PERFORMANCE.md#frame-times-in-0111).

- **0.1.10** cuts the GPU time spent on hidden surfaces and repeated scene reads. At 4K output, the chapter 2 walk reached 90.00 FPS on Balanced and 24.10 FPS on Quality without reducing resolution, samples or bounces. See [GPU cost and tradeoffs](GPU_PERFORMANCE.md#gpu-cost-in-0110).

- **0.1.9** speeds up Vulkan rendering and reuses projected shadows when the level and projection are unchanged. On the chapter 2 street, Performance reached a median 85.34 FPS across three short runs at 4K output (1080p internal). See [CPU and presentation timing](GPU_PERFORMANCE.md#cpu-and-presentation-timing) for the test conditions and other presets.

- **0.1.8** adds optional [physical Vulkan lighting](LIGHTING_ARCHITECTURE.md). The chapter 2 [stop and resume test](LIGHTING_VALIDATION.md#camera-stop-and-static-grain-in-018) now checks the first repeated frame, not just a settled camera. See [GPU measurements](GPU_PERFORMANCE.md) for preset tradeoffs.

- **Audio** — Apply the source's minimum distance before the first mixer callback. The imported-data test checks initial gain and stereo samples during playback, pause and resume. It rejects deliberately muted dialogue and music.
- **Opening and checkpoints** — The opening now samples a newly started first-draw camera clip on the following animation pass. The hallway replay records which collision stopped the player and verifies the actual checkpoint reload through the menu.
- **Controls** — Keyboard menus, a mapped controller and isolated chapter starts support repeatable checks. The optional SDL3 display probe leaves the running game on SDL2.
- **Vulkan** — Optional ray-query lighting, temporal filtering, render scaling, [FSR 3.1.6 and frame generation](FSR.md) are configurable separately from normal gameplay. Generation interpolates the world before drawing the current HUD on both images.
- **Water** — On Vulkan, [Enhanced water](WATER.md) draws every liquid with refraction, depth tint, reflections, glints, caustics and rings from footsteps, bullets and drips that stop at pool walls. Still pools stay calm. Each checked view adds 0.2 to 0.66 ms of GPU time at 4K output; `water_quality=0` and OpenGL draw the original passes unchanged.
- **Installation** — The importer, launcher and game coordinate access to an active installation. Packaging policy tests cover the activity marker. Distribution and release checks remain separate.

## Verification

The [opening replay](DEVELOPMENT.md#opening-replay) exercises New Game, movement, pause, resume and the first checkpoint. The [render matrix](../checks/render_matrix.py) also checks Vulkan validation output and records rendered and generated presentations separately.

Public checkpoints display the red Turkish save confirmation for five seconds using the original notification font. The imported-data interface check exercises a scripted save, a private transition save, a failed file rename and the exact expiry boundary. The message stays visible at 5000 ms and disappears at 5001 ms. Loading a checkpoint clears the outgoing messages.

The FSR-enabled and disabled configurations passed 12 CTests each. The separate imported-data checks covered the interface, first-frame sound gains and mixer output. The Harabe camera test measured mean absolute RGB error against the independently rendered halfway view. With internal HDR, the generated frame scored 0.743 against 3.928 and 3.976 for the adjacent frames. The opaque HUD marker matched exactly. [Test commands and SDR measurements](FSR.md#reproduction) are available.

On [`5cfc392`](https://github.com/sergen213/pusu-uyanis-linux/commit/5cfc392afa40e9bd95b460b5a242a8d07d305b66), the Vulkan replay used 686×515 internal resolution and 1024×768 output with filtered two-bounce indirect lighting and FSR frame generation. It recorded 570 upscales, 574 native and 560 generated presentation requests across the run. Checkpoint restoration returned zero position error. No Vulkan synchronization validation errors were reported. Counts include the intro and do not measure FPS.

### Chapter 14

The [chapter 14 replay](DEVELOPMENT.md#chapter-14-replay) on `c9aa2bf` reached scrolling credits on OpenGL, Vulkan raster and Vulkan ray queries using imported data. The player walked through the white room, lost control for the father scene and regained control for the final walk. Four mixer cursors advanced under dummy audio output. The first credit was visible in each 1024×768 capture.

The ray-query run used filtered two-bounce diffuse lighting, AO, contact shadows, FSR at 686×515 and frame generation. It recorded 4,891 upscales, 5,053 native and 4,839 generated presentation requests. Synchronization validation reported no errors. The scene clock advanced 382.310 seconds between the first observed sound and credits, compared with 381.052 on OpenGL and 381.062 on Vulkan raster without validation. Rendering load and validation settings differed. Exact timing parity remains open.

One Vulkan raster repeat on that build reached credits but first observed the final sound **23.636 seconds** after scene entry. An idle repeat measured 5.014 seconds. The original stall was not traced. A [controlled loading delay](DEVELOPMENT.md#loading-clock-regression) reproduced a clock error. The next simulation update charged the new scene for time spent loading it. The loop now resamples the counter after the final loading presentation.

On `2af3eee`, the game and verifier both check for the cue between its scripted start and the next steam deadline. All three runs reached scrolling credits. Both Vulkan runs passed synchronization validation. The RT run recorded 5,799 native and 5,583 generated presentation requests. These counts cover the whole replay.

| Renderer | First observation after scene entry | Furthest mixer cursor |
|---|---:|---:|
| OpenGL | 5.000 s | 99.707 s |
| Vulkan raster | 5.006 s | 99.683 s |
| Vulkan ray queries, FSR and frame generation | 5.027 s | 99.753 s |

The opening replay also restored the first checkpoint with zero position error on OpenGL and Vulkan with FSR frame generation. These checks use dummy audio output. Audible sync and original Windows timing remain unverified.

### Checkpoint audio

A checkpoint could report the expected music position while playing samples from another Ogg page. The native decoder now discards the prefix before publishing a restored stream and prepares the existing audio buffer before playback. The save format is unchanged.

On the imported `sound/music_1.ogg`, a separate decoder comparison matched uninterrupted stereo PCM and cursor positions in 185 single-buffer trials and 194 trials split into four mixer-sized buffers. These trials overlap. [Run the regression](DEVELOPMENT.md#audio-regression-with-imported-data) with your own import.

The trade-off is load time proportional to the saved position. Preparing a stream 299 seconds into the track took a median of about 107–108 ms in two sets of five warm trials. These timings exclude other checkpoint work and do not establish original FMOD behavior.

Checkpoint loading used to decode the same stream twice. The mixer now takes ownership of the stream prepared during validation. An independent test observed one decoder open for a valid save and an exact match at the saved cursor. A checkpoint with a valid checksum and an out-of-range music position failed before the scene changed. The current music kept playing.

### Private AppImage verification

A local test image of `2af3eee` installed from the original ISO. The [installation check](DEVELOPMENT.md#verify-a-fresh-appimage-installation) matched 9,488 imported files and 530 runtime files. Independent testing of the installed GTK launcher covered presets, restoration of saved settings and FSR recovery. The installed game passed the opening replay on OpenGL and Vulkan with ray queries, FSR and frame generation. Both runs restored the checkpoint with zero position error.

**Public release remains blocked.** The strict build reported 58 findings, including 21 input hash mismatches. The historical project entry also targets an older source revision and license text. A separate private build used the current project notice. The historical manifest and its source companions do not cover these new binaries.

## Screenshot input

The Vulkan build missed F11 when both key events arrived between frames. With event-based capture, OpenGL and Vulkan each saved exactly three gameplay PNGs for a hold, a short tap and another hold. Independent QA checked OpenGL. See the [reproduction steps](DEVELOPMENT.md#gameplay-screenshot-regression).

## Open findings

- The first hallway stop depends on the saved phase of door 04. Swapping only its 1005 and 1021 ms phases exchanged the two measured stopping distances, 72.172729 and 72.377563 game units. This identifies the native cause. Retail timing still needs a matching trace.
- A patched Windows run also failed to open the requested first mafia dialogue path. The [audio notes](DEVELOPMENT.md#audio-regression-with-imported-data) explain why the engine leaves it unresolved.
- A pre-fix diagnostic process crashed once without a reproducible stack. Later runs passed validation. The reported general flicker problem remains open.
- Isolated chapter starts do not exercise the preceding mission triggers. No chapter completion or full campaign pass is claimed here.
- The GPU checks do not establish physical scanout rates, end-to-end latency, behavior on other vendors or a release-ready AppImage.

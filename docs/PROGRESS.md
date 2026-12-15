# Native engine progress

The original game media stays on the player's machine. These results describe selected scenarios on Linux with a Radeon RX 7900 XTX and Mesa RADV. Full campaign completion and retail equivalence remain unverified.

## What changed

- **Audio** — Apply the source's minimum distance before the first mixer callback. The imported-data test checks initial gain and stereo samples during playback, pause and resume. It rejects deliberately muted dialogue and music.
- **Opening and checkpoints** — The opening now samples a newly started first-draw camera clip on the following animation pass. The hallway replay records which collision stopped the player and verifies the actual checkpoint reload through the menu.
- **Controls** — Keyboard menus, a mapped controller and isolated chapter starts support repeatable checks. The optional SDL3 display probe leaves the running game on SDL2.
- **Vulkan** — Optional ray-query lighting, temporal filtering, render scaling, [FSR 3.1.6 and frame generation](FSR.md) are configurable separately from normal gameplay. Generation interpolates the world before drawing the current HUD on both images.
- **Installation** — The importer, launcher and game coordinate access to an active installation. Packaging policy tests cover the activity marker. Distribution and release checks remain separate.

## Verification

The [opening replay](DEVELOPMENT.md#opening-replay) exercises New Game, movement, pause, resume and the first checkpoint. The [render matrix](../checks/render_matrix.py) also checks Vulkan validation output and records rendered and generated presentations separately.

The FSR-enabled and disabled configurations passed 12 CTests each. The separate imported-data checks covered the interface, first-frame sound gains and mixer output. The Harabe camera test measured mean absolute RGB error against the independently rendered halfway view. With internal HDR, the generated frame scored 0.743 against 3.928 and 3.976 for the adjacent frames. The opaque HUD marker matched exactly. [Test commands and SDR measurements](FSR.md#reproduction) are available.

On [`5cfc392`](https://github.com/sergen213/pusu-uyanis-linux/commit/5cfc392afa40e9bd95b460b5a242a8d07d305b66), the Vulkan replay used 686×515 internal resolution and 1024×768 output with filtered two-bounce indirect lighting and FSR frame generation. It recorded 570 upscales, 574 native and 560 generated presentation requests across the run. Checkpoint restoration returned zero position error. No Vulkan synchronization validation errors were reported. Counts include the intro and do not measure FPS.

## Open findings

- The first hallway stop depends on the saved phase of door 04. Swapping only its 1005 and 1021 ms phases exchanged the two measured stopping distances, 72.172729 and 72.377563 game units. This identifies the native cause. Retail timing still needs a matching trace.
- A patched Windows run also failed to open the requested first mafia dialogue path. The [audio notes](DEVELOPMENT.md#audio-regression-with-imported-data) explain why the engine leaves it unresolved.
- A pre-fix diagnostic process crashed once without a reproducible stack. Later runs passed validation. The reported general flicker problem remains open.
- Isolated chapter starts do not exercise the preceding mission triggers. No chapter completion or full campaign pass is claimed here.
- The GPU checks do not establish physical scanout rates, end-to-end latency, behavior on other vendors or a release-ready AppImage.

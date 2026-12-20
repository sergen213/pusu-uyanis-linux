# Enhanced water

With `water_quality=1` (the default) and the Vulkan renderer, every visible liquid is drawn as real water: you see
the bed through shallow pools, deep water takes the liquid's own colour, the room is mirrored in it, lamps glint on
it, and footsteps, landings, bodies, bullets and drips leave rings that spread, bounce off the pool's walls and throw light
patterns on the bed. Almost all water in this game is still, and still water stays still: nothing moves on it or
under it until something disturbs it. Only the canal in Sur içi drifts, with light rippling over its bed, and the
open harbour sea moves in a slow, low swell.

`water_quality=0`, the launcher's "1 Original" preset and the OpenGL renderer draw the original water passes,
pixel for pixel. The launcher toggle is "Enhanced water (Vulkan)" under Bloom; it is greyed out for OpenGL.

The look is a port of OpenUnderworld's Enhanced water (its shaders `water.frag`, `waves.glsl`, `water_surface.glsl`
and `water_field.comp`), whose surface model comes from smallcableboi's CC0 "Realistic Water with Traced and Simple
Reflection and Refraction V2". It is tuned for calm water: no ocean spectrum, no whitecaps, no tessellation and no
view from below the surface, since the camera never goes under water here.

## What is drawn

- **Refraction.** The scene behind the water is copied once the opaque world and the characters are drawn. Water at
  least a quarter of a metre deep traces its refracted ray through that copy. Shallower water, and the open sea, offset
  the copy by the surface slope. With ray tracing on, a refracted ray that leaves the screen or passes behind a
  foreground object is traced through the level.
- **Colour.** Each liquid keeps its authored look: its base pass tint is the colour deep water tends to, and its
  authored opacity is the share of the bed hidden through 0.4 m of water. Light is absorbed along the refracted path,
  so shallows are clear and depth darkens toward the tint. The open sea has no authored body colour; it uses a murky
  harbour teal under its own baked light.
- **Reflection.** Fresnel-weighted. The level's cube capture is the fallback; a screen-space march finds nearer
  geometry, and with ray tracing on the reflection is traced. Reflections fade in over the first 20 cm from a shore,
  and the last 2 cm of water blend softly into the bed.
- **Glints.** The light grid's dominant light gives a broad sheen, the added directional light (when enabled) a sharp
  highlight, and the level's emissive lamps a highlight each.
- **Caustics.** In the canal, light focused by its moving surface ripples over the bed, sharpest about a third of a
  metre down and fading past ten metres. In still water the bed shows light patterns only under rings: they appear
  where something disturbed the water and fade as the rings settle. The deep open sea has none.
- **Waves.** Two crossing noise layers (read from a small tiling texture drawn once). On still water they stand still,
  a faint fixed texture; puddles show it least. The canal's layers drift with its authored scroll, and the sea's move
  and add two long crossing swells.
- **Rings.** An interactive wave field (512 × 512 cells, 7 cm each, about 37 m across) follows the camera and lies on
  the water nearest the camera. Bodies wading or standing in it, each footstep, landings, bodies falling in, bullets
  and colliding particles kick it; while you walk through the water, your wake keeps spreading for the whole walk and the rings
  already made travel on as the field follows you. What happens on other water (another floor, the far end of the
  level) does not touch it. Moving to other water starts that water from calm; walking back and forth near the
  boundary between two pools does not. Cells outside every water surface at the field's height are walls, so rings
  bounce off pool edges and never cross into the next room. The field rests 12 seconds after the last disturbance and
  costs nothing then. The original splash particles still play.
- **Fine ripples.** A second field of the same size with 2.3 cm cells (about 11.6 m across) follows the camera too,
  set ahead of it along the view (from about 2 m behind to 10 m in front when it looks level),
  and carries what the main field's 7 cm cells cannot: the short ripples. Every impact kicks it at its true width (a
  bullet's crater about 4 cm, a foot's 3 cm), so each splash and step sends a train of thin concentric ripples out
  behind the main swell, the shortest slowest, as on real still water; a wading body's legs leave a fine wake.
  Waves longer than about 32 cm are removed there, so the two fields never carry the same wave twice, and the main
  field keeps every ring's swell, speed and life. The surface reads it with a smooth (Catmull-Rom) filter: crest
  lines a few centimetres wide, refraction and the bed light under the ripples follow them. It rests and wakes with
  the main field, so undisturbed water stays perfectly still. Pixels wider than two of its cells (far water) leave
  it out.
- **Foam.** Where the field churns (an impact's crater, a breaking crest) the water foams. The foam is drawn as
  froth, after photographs of froth on still water, not as a sheet: fresh froth is a dense, lumpy white body with
  only fine dark specks; as it drains, open bubbles of mixed sizes (about 0.5, 1.1 and 2.4 cm, the mix changing from
  place to place) appear, grow and join, each with a lip of its own brightness, and the edge breaks into clumps
  and loose islands. Old foam opens into lace and fades by breaking apart. It is lit by the place's light. Bubbles
  smaller than about two pixels are drawn as their mean, so distant foam does not shimmer. The bullet's original
  ring and splash sprites draw over it.

Still pools and the canal are drawn from their rest pose: the authored vertex wave would open cracks between a
surface's patch strips. The sea keeps its authored heave.

Translucent world surfaces lying wholly above every visible water surface, seen from above, are drawn after the
water so it cannot hide them. Particles are always drawn after it.

## Classification

`water_look` in [`src/water.cpp`](../src/water.cpp) decides per shader. Only `textures/3te_liquid/*` shaders that
draw something count; zero-pass markers (sound triggers, the hidden `shd_su` sheets), falls and wet decals stay
original.

| Kind | Rule | Ripple | Swell |
|---|---|---|---|
| still | default | 0.25 | none |
| flowing | the base image pass scrolls | 0.5 | none |
| sea | the first pass is an unblended environment pass | 0.8 | 5 units |

Overrides by name:

| Shader | Kind | Ripple | Where |
|---|---|---|---|
| `shd_kanal_suyu` | flowing | 0.5 | Sur içi canal, the only stream |
| `shd_sea_haydarpasa` | sea | 0.8 | Haydarpaşa harbour |
| `shd_sea_01` | sea | 0.8 | Black Sea (karadeniz) |
| `shd_sea_03` | still | 0.4 | sheltered cave mouth (magara_1) |
| `shd_dirty_water_01`, `_07` | still | 0.16 | small puddles |

Ripple 1 is OpenUnderworld's reference pool; nothing here reaches it.

## Cost

GPU frame time added at 3840 × 2160 on a Radeon RX 7900 XTX (RADV), Vulkan raster, against `water_quality=0` at the
same camera ([`checks/water_view.py`](../checks/water_view.py) `--bench`). Runs vary by about ±0.05 ms, more when
another program uses the GPU; harbour, open sea and cell were run three times (median, or the range seen).

| View | Chapter | Original (ms) | Added (ms) |
|---|---|---|---|
| cell | askeri_us_1 | 1.39 | 0.63 (0.40–0.65) |
| green pool | askeri_us_1 | 3.13 | 0.45 |
| canal | surlar_3 | 2.06 | 0.33 |
| cellar | surlar_4 | 1.37 | 0.41 |
| well | surlar_4 | 1.04 | 0.39 |
| puddle | surlar_1 | 1.69 | 0.20 |
| cave pool | magara_1 | 1.27 | 0.35 |
| cave lake | magara_2 | 3.26 | 0.49 |
| harbour | haydarpasa_limani | 1.67 | 0.64 (0.64–0.66) |
| open sea | haydarpasa_limani | 0.63 | 0.53 (0.52–0.55) |

A view without water costs nothing: no pass split, no copy, no field step. Still water no longer redraws the
moving bed-light pattern: measured again after that change, the cell added 0.56 ms (was 0.60), the cellar 0.34
(0.36), the cave lake 0.43 (0.45); the canal (0.32) and harbour (0.62) were unchanged.

The fine-ripple field and the froth foam, measured before and after at 3840 × 2160 with ray tracing (Balanced) and
FSR Quality, every run alone on the GPU, two runs each (runs another program overlapped were repeated). The water's
own cost (`water_view.py --bench --rays --fsr quality`: enhanced minus original passes, the field running after a
splash), mean of two, before → after in ms: cell 0.31 → 0.38, canal 0.21 → 0.19, cave lake 0.27 → 0.29, cellar
0.22 → 0.22, harbour 0.36 → 0.39, open sea 0.31 → 0.29; runs vary by about ±0.1. Whole frame with a body walking
through the water close to the camera, median ms per frame: cell 14.45 → 14.45, canal 10.92 → 11.04, cave lake
13.82 → 13.90. On still water they cost nothing (the fields rest).

## How it is checked

- `check_water` (CTest `water`): classification, the event recorder, the wave field's rest/kick/idle rules, bodies
  and rings, the detail field's narrow kicks and a wake that is the same at 30 and 144 frames a second, the wall
  sheets, dropping events while no water is in view, and a canal walk with a body standing in a pool on another floor
  (the field stays on the canal and never starts over).
- [`checks/water_seq.py`](../checks/water_seq.py): frame sequences. `still --view V` measures how much the water
  changes between frames with nobody disturbing it, then after one splash; `walk --place X Y Z` walks the player
  through the water (`--slow` walks instead of running, `--follow` watches from a camera that moves with the player,
  `--debug 8` logs the wave field each frame, `--debug 6 --hdr 0` shows the rings in colour). It also takes a build
  of another checkout, for before/after comparisons.
- [`checks/water_view.py`](../checks/water_view.py): fixed cameras over every water spot. Each view captures the
  original passes, the enhanced surface and two frames of a ring, under Vulkan synchronization validation. Options:
  `--rays`, `--preset`, `--msaa`, `--scale`, `--fsr`, `--framegen`, `--hdr 0`, `--fog` (forced linear fog),
  `--bench` with `--width 3840 --height 2160`.
- [`checks/water_play.py`](../checks/water_play.py): real gameplay, no injected disturbance. askeri_us_1 opens with
  the player in the flooded cell under its opening fade (`--no-ui`); the script walks, looks down and fires at the
  water. `--strip N` captures the walk, `--camera` watches from a fixed point.
- `checks/launcher_presets.py` covers the toggle and the presets (Original turns it off, the others on).

Undisturbed still water, mean change over the water between frames half a second apart (0–255, 1280 × 720), before
and after it was made still: cell 0.60 → 0.00, cellar 1.92 → 0.00, green pool 0.52 → 0.00, cave lake 0.35 → 0.005,
cave pool 0.07 → 0.00, well 0.06 → 0.00, puddle 0.03 → 0.00. The canal is unchanged (4.28: its drift). A splash still
makes rings that change the water by 0.2 to 3.4 over the next two seconds. Walking 12 seconds through the canal, the
rings round the player never go out; before, the field started over every 1.3 seconds.

Each footstep in water kicks the field once, at the foot (strength 0.25: a dip 6 cm deep, 15 cm across). On the same
slow canal walk (`walk --place 400 304 70 --frames 420 --slow`) the field received 25 kicks, one every half second
of walking (frames 10, 25, 40, …), where it received 1 before the footstep fix; the cell stays at 0.00 with nobody
in it. `checks/game_triggers.cpp` covers the step itself: a walk cycle on a floor gives two steps at the feet, and
none when the floor is out of reach.

After the fine ripples and the froth foam: undisturbed water still changes by 0.00 between frames in the cell,
cellar, well and puddle, 0.005 in the cave lake and 4.28 in the canal, as before; the slow canal walk still gives 25
kicks and no restart, the same as before; `water_quality=0` (Vulkan, gameplay at 4K) and OpenGL (every view) are
pixel-identical to before.

These scripts need a display; run them in a private one, for example a `kwin_wayland --virtual` session. After the
still-water change every view ran clean under validation with the default settings, as did the cell, canal, cave lake
and harbour with the Ray-Traced preset (Balanced); the harbour and open sea were pixel-identical to before. The full
pass before it was clean too:
validation reported nothing with ray tracing on, every lighting preset, MSAA 4, render scale 75, FSR with frame
generation, HDR off and fog; `water_quality=0` matched `main` pixel for pixel on Vulkan (cell, cave lake) and
OpenGL was unchanged.

`PUSU_WATER_DEBUG` shows one input: 1 normals, 2 refraction (green traced, magenta guessed, blue path length),
3 reflection confidence, 4 glints, 5 Fresnel, 6 the wave fields, 7 depth / directed light / shore. 8 or more only logs
the bodies and how many surfaces were deferred each frame.

## Limits

- The camera never goes under water, so the view from below is not drawn.
- `shd_sea_01` is classified but unchecked: karadeniz cannot be started with `--chapter`.
- A translucent surface that reaches below the water and stands in front of it is still drawn before the water.
- In dim, very shallow water (the cell) rings read mainly where a lamp or window is mirrored.
- Ray-traced refraction shows the hit surface as the shared hit evaluator lights it, which can differ slightly from
  the raster image next to it.

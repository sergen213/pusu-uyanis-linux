# Rendering issues and evidence limits

The chapter 2 street replay tests native physical lighting at a camera stop. It does not establish flicker-free playback in every level, at moving silhouettes or with frame generation.

## What was isolated

- **Physical AO/GI shimmer at a fixed pose.** Independent directions on every frame could trigger history rejection even with unchanged visibility. After stabilizing directions, changes of history age could still perturb packed visibility. The [fixed-view regression](LIGHTING_VALIDATION.md#fixed-view-regression-after-stabilization) now compares entire frames, including age transitions. This result is specific to the physical guide, not the earlier raster reports below.

- **Motion to rest.** The previous guide discarded temporal averaging on the first repeated pose. The [replay](../checks/lighting_replay.py) now checks the entire stop against the arrival image and verifies movement before and after it.

## Limits

- Synchronous readback changes GPU overlap and cannot certify display presentation. External Vulkan captures have sometimes been black. A black compositor image alone is not evidence of missing geometry. Conversely, a correct readback cannot rule out a presentation problem.

## Object shadows, lamps and bounce: known limits

- Soft shadow edges are found by four fixed probes per light (two for weaker lamps) and refined with a rotated spiral. Edges covering less than about a fifth of a light can be missed, and a fine grain remains in wide penumbras at 720p.
- Bounce light and occlusion are blended over up to 24 frames. After objects move about 83% of the change in chapter 2 shows on the next frame (direct light and shadows); the bounce share settles over about 20 frames, 0.1 s at 240 Hz (`rt_visible.py --response`). Effect lights (flashes, fire) light surfaces directly but do not bounce.
- A frozen frame (same simulation time and camera) repeats exactly. While time passes at rest, accumulation keeps adding samples: in chapter 2 consecutive still frames differ by about 0.3 of 255 on average.
- A lamp is recovered only where the light grid points at a lamp-like object or surface. A baked light with no visible fixture is handled through the grid's single direction, so it gives one soft shadow instead of one per lamp.
- Up to 40 lamps and six effect lights are listed per frame, nearest the camera first. Each pixel traces its strongest two to four.
- Levels without a flat ambient floor get no added bounce on walls; their lightmaps already hold soft light.
- Effect-light brightness is a calibrated guess from sprite size, colour and opacity, not authored data.
- The level's own sun shadows stay baked and soft.

## Dark bands and stripes (fixed) and how to look for new ones

Reported in chapter 9: dark bands at the foot of walls and in corners, banded floors and a streak along a wall. Causes were occlusion from level geometry applied again in a level whose bake already holds soft light, occlusion darkening the traced bounce as well as the floor it replaces, one stratum shift per frame shared by the whole screen (a diagonal sampling pattern survived accumulation) and a highlight from a lamp hidden behind a wall. Window panes on both ray paths showed black edge bands and striped curtains because the traced mirror image replaced the authored cube image at full strength. See [global illumination](GLOBAL_ILLUMINATION.md) and [reflections](RAY_TRACED_REFLECTIONS.md).

`checks/rt_stripes.py` renders one frozen pose with rays, with every ray effect off and with each effect off in turn, and again with characters and props hidden against the raster image. It reports thin dark runs, banded rows or columns, elongated dark bands on walls and floors (`--max-bands 0` fails on any) and the strongest regular pattern of the lighting ratio (informative: corrugated sheet scores too). `--source` lets it probe an older checkout read-only; `--preset enhanced_gl` and `original_gl` capture OpenGL for comparison. The thick black kerb line in chapter 2 is in the OpenGL Original image as well; it is not a ray tracing defect.

## Physical lighting: where to look

1. **Grain on a moving shadow or reflection.** Compare `rt_debug=7` (direct), `10` (visibility) and `9` (specular) along the same path. Direct and specular samples are not temporally filtered by the lighting guide. Fixed patterns can repeat exactly at rest yet alias in motion. White visibility also means no contributing source; inspect [direct lighting](RAY_TRACED_SHADOWS.md) alongside it.
2. **Trails or flashes behind an actor.** Compare AO (`11`) and diffuse GI (`8`) with filters off, AO only filtered, and both filtered. A single-sample guide can disagree with multisampled coverage. Changed blockers can alter lighting without changing receiver depth or normal. Real-time physical shading uses [current-frame samples](DENOISING.md); test temporal upscaling separately. Bright joint GI clips at the guide's per-channel ceiling, unlike unfiltered transport.
3. **Light crossing a wall or disappearing at a cutout.** Check the depth writer, culling and alpha coverage, current pose and [acceleration admission](RENDERING_AUDIT.md) before adjusting bias. A missing caster cannot be recovered by filtering. Keep residual baked light, emission and sky separate from direct visibility. The original bake is not decomposed into individual sources, so a shadow need not produce black pixels and a brighter frame does not prove energy conservation.
4. **Changes after a cut, resize or setting switch.** Hold exposure fixed and compare native frames before enabling upscaling, automatic exposure or generated presentations one at a time. Compare the first valid frame and a settled sequence. History confidence (`16`) is age-based; local variance (`17`) measures AO only; `18` also marks missing history. Switching debug views itself invalidates history. Use separate runs with one view held constant. Camera motion (`6`) is not a skinned velocity readback.

## Reproduce without hiding the symptom

Use a private display, separate profiles, unmodified imported data and new evidence directories. Record the executable and shader revision, GPU and driver, level and tick, camera transform, animation state, exposure, sample settings, internal and output dimensions, and whether each frame was native or generated.

1. Run the [return sweep and live walk](DEVELOPMENT.md#compare-returning-camera-views). The frozen 11-step cycle covers both frame-slot parities, not necessarily all swapchain images. The walk checks neighboring frames for dark lines that a repeatability test alone would miss.
2. Compare [physical replay](../checks/lighting_replay.py) captures at one bookmark with one effect changed at a time. A different debug image only proves that output changed. A filters-off comparison cannot validate filtered history.
3. For filtered comparisons, capture a fixed sequence, a pan, an actor uncovering a wall and the return after a cut. Compare guide age and per-channel changes on matched surfaces, keeping newly exposed pixels separate. Check cold-start versus settled error against an independently sampled fixed view. A flat variance image is not proof of convergence.
4. If a defect depends on overlap, repeat without readback. Compare validation logs and a GPU capture of the affected submission against the previous one: attachment clears and transitions, descriptor and slot ownership, acceleration writes before queries, normals, depth, motion, finite hit values and ray origins. Record synchronization and GPU-assisted validation separately. A silent log without evidence that the requested checks ran is inconclusive.

These checks do not substitute for long gameplay, cinematic and level transitions, repeated resolution changes or testing on other GPUs. Keep failures, including isolated pixels, separate from [new lighting measurements](LIGHTING_VALIDATION.md).

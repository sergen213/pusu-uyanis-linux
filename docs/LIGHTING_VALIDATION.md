# Lighting validation

Run from the source root on a private Vulkan display with an imported game, a Ninja build, the Khronos validation layer, Pillow and NumPy. Use fresh output directories. These opt-in probes compile temporary drivers against the game build, not a separate rendering model.

```sh
python3 checks/lighting_lab.py --build build-fsr --data .work/native-import --out /tmp/pusu-lab
python3 checks/lighting_replay.py --build build-fsr --data .work/native-import --out /tmp/pusu-walk
python3 checks/ray_areas.py build-fsr .work/native-import /tmp/pusu-panels --physical
python3 checks/lighting_reference.py --build build-fsr --data .work/native-import --out /tmp/pusu-street --chapter 2 --samples 32
```

## Controlled measurements

RX 7900 XTX, RADV. All 17 checks passed at 640×480 on the final build both normally and with GPU-assisted validation confirmed in `finalGpuav/game.log`. Instrumentation adds cost; never use that run for timings. Measurements are decoded scene values unless marked otherwise.

Local evidence (not bundled with the source): `.work/lighting.QShj2j/walk.webp` shows original, legacy RT and physical RT. `.work/lighting.QShj2j/rooms.webp` shows the five chapter comparisons. The `finalLab` and `finalGpuav` subdirectories contain the controlled captures and reports.

- Doubling point distance gave 0.47353 → 0.11954 (3.96:1). Baked 0.05127 plus direct 0.47353 yielded 0.52638. This checks one contribution, not identification of every baked source. Moving the light left 0.08106 at the old site and 0.47353 at the new one.
- Moving the occluder reversed the dark side (0 blocked, 0.06690 clear). Cutout and shadow bypass restored 0.06690. Penumbra grew from 6.5 to 19 pixels; repeated stationary shadow changed zero codes. Scattering with the source visible measured 0.05097 versus zero blocked.
- Around a corner with zero direct light, indirect red/blue measured 0.04331/0.01544. Disabling the light or removing the bounce wall gave zero. Emissive transfer raised the receiver from 0.05127 to 0.09759.
- Normal/grazing dielectric response measured 0.02029/0.12806 against 0.02012/0.12810 expected. Uniform radiance 0.50289 was preserved in both samples. The off-camera card reflected at 0.47932, zero with card or reflections removed. Roughness lowered the peak to 0.06895 and raised the fringe from zero to 0.01418. Some sampling grain remains.
- Accumulated lab RMSE fell from 0.21918 to 0.07659; mean 0.33830 versus 0.33781 expected. The exposure step check passed. This is not proof of convergence at every pixel.

## Moving gameplay and toggles

`final/report.json` in the same local run: 12 fixed-step walking frames in chapter 2 with camera and player motion, live F5/F12 override and restore, then a frozen 3600 ms pose at 640×480. Repeat and restore matched exactly. Against physical, changed pixels: original 305817, previous RT 290459, sun off 83006, sun moved 109597, shadows off 197700, AO off 40133, GI off 267842, continuation off 208486, reflections off 38866, sky off 73193. Counts show contribution, not correctness. No panel candidates: disabling local lights changed zero. In `windows` (laboratuar, 4000 ms, 1024×768), toggling panels changed 4552 pixels by up to 67 levels, versus zero on raster.

Confidence and disocclusion views changed 214602 pixels each on warmup; variance changed 82121. A 64-unit camera excursion and return recovered cold output. Rescaling physical GI history and spatial rejection to the guide range reduced mean absolute 8-bit RGB change over seven settled pairs from 0.824 (`stability`) to 0.099 (`final`); pixels changing by more than two codes averaged 44567 → 670. Worst change still 51. Fixed-time exposure repeat was identical. These short tests do not exclude shimmer, trailing, or leaks during longer motion.

## Fixed-view regression after stabilization

At the same chapter 2 pose, changes previously peaked at 51 codes. With a deterministic per-pixel guide, four pixels still changed by one code when history crossed age 8 or 16. Packing visibility independently of age removed those changes. `checks/lighting_replay.py` requires zero differing pixels over seven settled pairs with four requested samples and two additional comparisons each at one and two samples. All eleven matched exactly (`.work/lighting.EEdic3/walk/report.json`). These tests use native 640×480, fixed exposure and no FSR. They exercise the tiers' ray budgets, not their output scaling.

Comparing `stable` to `walk` in the same run, moving opaque face rejection into traversal preserved all pixels in the original, legacy, unfiltered physical, direct, visibility, AO, indirect and specular captures. Filtered results intentionally differ because spatial support changed. A stationary pattern can retain fine grain. Matching fixed-camera frames does not rule out noise on moving edges, FSR jitter or generated frames.

## Camera stop and static grain in 0.1.8

The chapter 2 replay now holds walking frame eight for 13 more presentations with the joint filters on, then resumes movement. Every repeated RGB image matched the arrival image; the neighboring moving views differed. Previously the first repeat changed by up to 57 codes. The separate fixed-pose checks still require exact matches across all three tested tiers.

At the final 640×480 pose, compare `settled19.png` against the same mean of 32 independent reference-mode screenshots, in display space. Subtract the grayscale reference from each image, subtract a Gaussian blur (sigma 1 pixel) of that residual, and measure RMS. The result fell from 1.7435 to 1.6249 codes (6.8%). This measures fine-scale error, not just noise: edges, sampling bias and finite reference noise also contribute. It does not measure generated frames.

## Matched hybrid reference

`rooms.webp` groups realtime, accumulated and error views. Local `rN/report.json` results at 4000 ms, no sun, no saturated reference samples. Split error compares subsets of the reference, not the game to an independent ground truth.

| Chapter | Samples | Linear RGB RMSE | MAE | Split RMSE first → last |
|---|---:|---:|---:|---:|
|1 room|8|0.01198|0.00744|0.00603 → 0.00304|
|2 street|32|0.01322|0.00568|0.00749 → 0.00187|
|4 stone corridor|8|0.00441|0.00207|0.00093 → 0.00045|
|5 fenced exterior|8|0.00357|0.00131|0.00407 → 0.00205|
|9 interior|8|0.01251|0.00372|0.00672 → 0.00328|

Independent image review found warmer upper windows and more crate detail versus legacy, but dimmer windows versus original. Street pavement, eaves and doorway are brighter than the accumulated result. The dark curb stripe spans all variants; triangular GI boundaries and a foreground seam are visible in isolation. Chapter 9 shows a large localized difference on the white garment. See [reference limits](PATH_TRACING_REFERENCE.md), [performance](GPU_PERFORMANCE.md) and [known issues](RENDERING_KNOWN_ISSUES.md). No campaign-wide, cinematic, other-vendor or sustained refresh certification.

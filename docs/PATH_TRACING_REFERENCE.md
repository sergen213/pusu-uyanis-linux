# Comparing real-time and reference lighting

Run this from the repository root on an isolated display with Vulkan hardware ray queries. Use a current Ninja build of `pusu-game`, the extracted game data, Python 3, NumPy and Pillow. Choose a **new** output directory.

```sh
python3 checks/lighting_reference.py --build build --data "$DATA" \
    --out /tmp/pusu-reference-2 --chapter 2 --samples 64
```

Chapter 2 (Harabe) and 64 samples are the defaults. `--chapter` also accepts a native chapter ID. Increasing `--samples` increases the number of independent render submissions, not the number of simulation steps. Use a power of two to include the last sample in the split comparison. One sample is a capture check only.

## What stays fixed

The tool builds a temporary driver with the game's own compile and link flags. It uses an isolated chapter profile, requests 640 × 480, advances with a 1/30 s step and freezes the 120th frame with a loaded level. Keep the window free of input and resizing. Both renders borrow the **same** scene, including camera, animation pose, materials, particles, lights and clock. No gameplay update or HUD draw occurs between them.

The comparison is one RT Quality frame at native resolution, not the preset's usual scaled output. The reference switches to `rt_quality=5` and `rt_samples=1`, clears the accumulator and varies the ray sampling phase on each submission. Both sides disable MSAA, temporal filtering, reconstruction, FSR, generated frames, legacy motion blur, automatic exposure, bloom and the optional virtual light. The report records the actual native extent, camera transform, game tick and GPU. This synchronous readback is **not** a performance benchmark.

## What the reference estimates

Primary visibility still comes from rasterization. The reference samples indirect transport from those visible surfaces with Vulkan ray queries. Diffuse directions use a cosine-weighted hemisphere. At secondary hits, Fresnel controls the choice between a rough specular continuation and a diffuse continuation. The path weight accounts for the choice probability. Next-event estimation samples lights with visibility rays; nearby rectangular emitters can be sampled by solid angle. Russian roulette limits long paths, with a maximum of eight indirect hits when additional bounces are on.

This is a hybrid reference for this renderer, not independent ground truth. The secondary hit model, authored baked lighting at the path boundary, sky approximation, finite depth and limited set of explicit emitters can bias the result. Explicitly sampled panels are excluded from diffuse emission hits to avoid counting them twice; this is not full multiple importance sampling across all emitters and BSDFs. More samples reduce stochastic error but cannot correct shared material or lighting errors. Selecting Reference in the game alone does not freeze the scene or accumulate frames.

## Reading the output

- `reference.npy` and `realtime.npy` contain top-left-origin float32 scene-linear RGB, indexed by row, column and channel. The probe uses `rt_debug=20` **after** scene passes have blended and **before** tone mapping. It decodes each UNORM8 channel `b` as `(2^(8 b / 255) - 1) / 16` before summing in double precision. This is a quantized HDR transfer, not lossless floating-point readback. Negative values map to zero, and the highest code represents 15.9375. Check both saturated-channel fractions in `report.json` before judging bright sources.
- `reference.png` and `realtime.png` use the same fixed preview mapping, `c / (1 + c)` followed by sRGB encoding. `absolute-error.png` uses that mapping on the absolute **linear** difference. Compare these previews without independent exposure adjustment.
- `report.json` reports linear RGB RMSE, mean absolute error and the signed mean per channel (real-time minus reference). Positive bias means the real-time result is brighter in that channel. Inspect the error image to distinguish localized shadow or reflection errors from a broad lighting offset.
- `convergence` compares disjoint first- and second-half means at 2, 4, 8, … submissions. A noisy split is not a converged reference. Increase the sample budget until split RMSE is small relative to the discrepancy under study, and inspect the relevant region at successive budgets. A small whole-frame error can hide a bright local defect. Multi-sample captures reject an unchanged first-to-final mean rather than treating a stuck phase as convergence.

`settings.ini` records the starting comparison settings. `game.log` records the capture and checkpoint counts. Temporary sums and the driver are removed on exit.

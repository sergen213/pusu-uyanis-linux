# Vulkan lighting performance

For 3840×2160 output on RX 7900 XTX (RADV NAVI31, driver 109064194), use `lighting_preset=performance`. Leave `rt_max_height=0`: capping at 720p now gains less than one FPS on the street at a noticeable cost in detail. Neither setting is native 4K shading. No measured physical configuration reached 120, 144 or 240 native FPS (8.33, 6.94 or 4.17 ms).

## Performance preset: repeatability check

Three serial runs per configuration on the same chapter 2 street, with no concurrent container build or other benchmark. Each run used 3840×2160 output, 1920×1080 internal, eight warmup frames and 32 measured frames, no sun, FSR or generated frames. Each timing column is the median of three run means in ms. The gap is `frame_ms − gpu_main_ms` per run, not a CPU timer: recording, queueing and presentation can overlap GPU execution.

|Configuration|Average FPS by run|Frame|GPU|Gap|Guide|
|---|---|---:|---:|---:|---:|
|0.1.8 release|72.07, 72.61, 72.66|13.772|12.147|1.632|4.864|
|Classify surviving depth writers while packing passes|71.54, 70.94, 72.93|13.978|12.160|1.818|4.875|
|Also skip physical guide history outside diagnostics|72.18, 72.63, 72.81|13.769|11.915|1.867|4.677|

The earlier 72.84 FPS run had a 1.283 ms gap; the single 71.26 FPS release run had a 1.813 ms gap. The release repeats do not show a consistent 2% FPS loss. Removing the separate writer scan did not shrink the gap. Skipping the previous receiver in normal physical shading saved about 0.2 ms of guide work without a clear throughput change. The temporal upscaler still uses depth and surface ID. These runs do not isolate CPU cost or display latency.

## 0.1.8: motion-to-rest filtering

Chapter 2 street, 3840×2160 output, eight warmup frames and 32 measured frames per run, no generated frames or FSR. The 1% low represents the slowest sample. Compare with the previous filter below, not with a different game version.

|Preset|FPS avg / 1% low|Mean GPU ms|Mean guide ms|
|---|---:|---:|---:|
|Performance|71.26 / 67.64|12.221|4.924|
|Balanced|52.23 / 48.99|18.856|8.029|
|Quality|12.87 / 12.30|76.997|42.195|

With the sun enabled, Performance measured 63.30 / 57.67 FPS versus 61.19 / 55.45 previously. Without the sun, Performance GPU time fell but average FPS also fell slightly. These short runs cannot establish sustained frame rates.

## Earlier guide stabilization and hardware face rejection

Same walk and feature settings as below. All times in milliseconds; GPU stages are means.

|Preset|Internal|FPS avg / 1% low|Frame p50 / p95 / p99|GPU|AS / guide / world / post|Peak MiB|
|---|---|---:|---:|---:|---:|---:|
|Performance|1920×1080|72.84 / 66.71|13.443 / 14.859 / 14.990|12.446|0.406 / 5.147 / 6.425 / 0.468|564.5|
|Balanced|2573×1447|43.01 / 40.64|23.171 / 24.342 / 24.606|22.706|0.352 / 11.859 / 9.928 / 0.567|674.7|
|Quality|3187×1793|10.14 / 9.61|98.490 / 103.881 / 104.026|98.007|0.352 / 63.241 / 33.711 / 0.703|799.3|
|Performance capped|1280×720|73.30 / 68.93|13.584 / 14.208 / 14.507|9.750|0.418 / 3.404 / 5.523 / 0.423|494.5|

With stabilized sampling, no opaque guide texture fetch and simpler terminal hits, Performance measured 63.67 FPS. Moving opaque face rejection into traversal and adjusting spatial weights brought that to 72.84. [Matched images](LIGHTING_VALIDATION.md#fixed-view-regression-after-stabilization) check visibility. These measurements do not isolate individual shader instructions. The 720p cap still saves GPU time, but the equivalent reduction did not appear in present intervals.


## Earlier baseline: chapter 2 moving replay

Private KWin, fixed-step walk, eight warmup frames followed by 32 native frames per run. No generated frames, validation, vsync, MSAA, debug overlays or adaptive exposure. Hardware queries, shadows, contacts, sky, AO, diffuse GI, joint filters, reflections, local lights, HDR tone mapping and bloom enabled. This street has no selected emitter panels, and the sun is disabled unless specified. Temporal scaling except on FSR rows. Performance/Balanced/Quality request 1/2/4 samples; Quality also enables continuation and volume. Flags do not imply visible contributions. See [image tests](LIGHTING_VALIDATION.md).

|Run|Internal|FPS avg / 1% low|Frame ms p50 / p95 / p99|GPU ms mean|Peak device-local MiB|
|---|---|---:|---:|---:|---:|
|Performance before early depth|1920×1080|46.82 / 44.39|21.305 / 22.339 / 22.529|21.233|564.5|
|Performance final|1920×1080|62.43 / 58.56|15.949 / 16.912 / 17.075|15.931|567.5|
|Performance capped final|1280×720|71.99 / 67.93|13.941 / 14.492 / 14.720|12.283|497.5|
|Balanced|2573×1447|32.79 / 31.33|30.442 / 31.808 / 31.913|29.928|677.7|
|Quality|3187×1793|7.71 / 7.29|129.493 / 136.607 / 137.176|129.384|802.3|
|Performance FSR Ultra Performance|1280×720|50.03 / 46.91|20.110 / 21.177 / 21.316|19.163|1822.8|
|Same FSR + sun|1280×720|41.91 / 38.77|23.790 / 25.394 / 25.795|23.026|1822.8|
|Performance capped|960×540|73.81 / 69.08|13.367 / 14.183 / 14.476|10.980|473.7|
|Same cap + sun|960×540|69.66 / 63.67|14.304 / 15.464 / 15.707|14.002|473.7|
|Performance capped|640×360|72.88 / 68.91|13.692 / 14.306 / 14.511|10.010|453.3|

Only the two final rows labeled as such use the adjusted physical filter thresholds. The 1% tail is one frame at this sample count. These are short throughput probes, not sustained pacing or scanout measurements. Device-local heap usage is not a sum of individual RT allocations.

## Where time went

Mean GPU timestamps in milliseconds. Guide includes tracing and history; world includes shading, spatial reconstruction and secondary rays. Intervals are not per-effect estimates. FSR-associated work spans intervals; do not interpret setup as the entire cost of FSR.

|Run|AS|Setup|Guide|World|Post|
|---|---:|---:|---:|---:|---:|
|Before early depth|0.348|0|7.523|12.906|0.456|
|Performance final|0.352|0|6.846|8.264|0.469|
|Capped 720 final|0.413|0|4.380|7.083|0.407|
|Balanced|0.356|0|16.322|12.675|0.575|
|Quality|0.349|0|84.918|43.388|0.729|
|FSR|0.363|6.293|4.281|7.089|1.136|
|FSR + sun|0.363|6.312|5.522|9.687|1.142|

Opaque early depth avoids shading hidden fragments; alpha coverage still needs its own variant. Before final filter tuning the optimized 1080p run measured 60.91 FPS with 8.251 ms world time. AS costs were small relative to guide and world. Reducing height below 720 barely helped throughput. A faster guide alone cannot fit 240 Hz: even at 360p the world interval averaged 6.328 ms. No inference of hardware occupancy or CPU bottleneck from timestamps alone.

## Reproduction

Set `ASSET_ROOT` to your imported game directory. Use a fresh `--out` directory for each run and point the analyzer at its report.

```sh
python3 checks/lighting_replay.py --build build-fsr --data "$ASSET_ROOT" --out /tmp/pusu-timing --bench --preset performance --width 3840 --height 2160
python3 tools/lighting_stats.py "$(jq -r .gpu_csv /tmp/pusu-timing/report.json)" --replay
```

Use `--max-height 720` or `--fsr ultra_performance`, not both. Add `--sun` for directional light. For ordinary play set `PUSU_GPU_CSV` to a writable CSV path and omit `--replay` in the analyzer.

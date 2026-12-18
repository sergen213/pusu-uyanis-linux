# Vulkan lighting performance

For 3840×2160 output on an RX 7900 XTX (RADV NAVI31, driver 109064194), start with `lighting_preset=balanced` and `rt_max_height=0`. It kept more detail than Performance at a similar frame rate on the chapter 2 street. Performance offers more GPU headroom. Quality adds a second bounce and ran above 30 FPS here with the virtual sun off. None of these scaled presets shades at native 4K.

## Visible ray tracing over the bake

Ryzen 5950X, RX 7900 XTX (RADV), 3840×2160 output, the fixed chapter 2 walk of `checks/lighting_replay.py --bench`, eight warm-up and 32 measured frames, no VSync, FSR, frame generation, validation or readback. "Before" is main with this work's design note only (a315730), two runs each; "after" is agent/rt at the end of this work (object shadows with probe rays, recovered lamps, effect lights, accumulated bounce with smooth normals, Fresnel glass). GPU time is the main command buffer; FPS also depends on CPU load, which varied on this machine (a second Balanced run gave 93 FPS with the same GPU time).

|Preset and internal size|Native FPS before → after|Main GPU ms before → after|World ms before → after|Guide ms after|
|---|---|---|---|---|
|Performance, 1920×1080|128.0 → 117.6|4.51 → 5.72|1.82 → 2.90|1.95|
|Balanced, 2573×1447 (launcher Ray-Traced)|127.6 → 108.3|6.79 → 8.87|2.69 → 4.50|3.41|
|Quality, 3187×1793|36.7 → 33.2|27.26 → 29.44|8.58 → 10.26|18.07|

The added time is in the world pass: four probe rays toward the strongest lamp, two toward the next ones and four toward the grid's light for every lit pixel, more only at shadow edges, plus one level-visibility ray for a floor highlight. Those rays use an acceleration structure that holds characters and props without the level, which cut the world pass from 8.2 to 3.9 ms against tracing the full scene with an instance mask. Rays toward a lamp stop short of its fixture; before that every lamp was shadowed by its own housing. Performance and Balanced were limited by the CPU and presentation at about 128 FPS before; the frame rate now follows the GPU on Balanced.

Bounce light is accumulated over frames in the guide pass; a repeated frozen frame copies its stored estimate and traces nothing. Smoothing level normals happens once at load.

## GPU time in 0.1.12

Compared with 0.1.11 on a Ryzen 9 9950X3D and RX 7900 XTX at 3840×2160 output. Each value is the median of three interleaved chapter 2 walks per build, eight warmup and 32 measured frames per walk. VSync, frame generation, FSR, validation and screenshots were off. These are short comparisons, not sustained gameplay figures.

|Preset and internal size|Virtual sun|Main GPU ms, 0.1.11 → 0.1.12|GPU time saved|
|---|---|---:|---:|
|Quality, 3187×1793|Off|40.760 → 26.954|33.9%|
|Quality, 3187×1793|On|61.162 → 53.438|12.6%|
|Balanced, 2573×1447|Off|9.703 → 6.716|30.8%|
|Balanced, 2573×1447|On|14.949 → 12.808|14.3%|
|Performance, 1920×1080|Off|6.018 → 4.885|18.8%|

Quality frame time fell from 40.873 to 26.971 ms (24.5 → 37.1 FPS) without the virtual sun and from 61.096 to 53.447 ms (16.4 → 18.7 FPS) with it. Without the sun, Balanced and Performance finished GPU work before the next frame was ready. Their GPU savings give more headroom, not a proportional FPS gain.

Quality retained four samples, both GI bounces, reflections and filtering. All 136 reference, lighting lab and replay images matched 0.1.11 byte for byte, including 15 captures at 4K output. All 24 stopped-camera comparisons showed zero changed pixels.

## Frame times in 0.1.11

Compared with a fresh run of 0.1.10 on the same Ryzen 9 9950X3D and RX 7900 XTX. Each result is the median of three interleaved chapter 2 walks per build, with eight warmup frames, VSync off, no frame generation, FSR, validation or screenshots. The presets use scaled internal resolutions. These short comparisons are not sustained gameplay measurements.

|Output and preset|Measured frames per run|Frame ms, 0.1.10 → 0.1.11|Main GPU ms, 0.1.10 → 0.1.11|
|---|---:|---:|---:|
|1920×1080 Performance|12|11.056 → 9.897|5.784 → 5.403|
|1920×1080 Balanced with virtual sun|12|10.933 → 9.830|7.980 → 7.915|
|3840×2160 Performance|32|10.964 → 9.824|6.114 → 6.027|
|3840×2160 Balanced|32|10.964 → 9.865|9.768 → 9.708|
|3840×2160 Quality|32|40.835 → 40.784|40.791 → 40.748|

Most of the gain came from less CPU work. At 4K output on Balanced, CPU upload time fell from 1.423 to 0.755 ms and CPU post-processing time from 0.616 to 0.048 ms. Acquisition and presentation together stayed near 0.03 ms. Device-local heap usage fell by about 56 MiB in this scene. Quality remains GPU-limited. All 130 comparison images matched 0.1.10, including the HUD and nine 4K-output captures.

## GPU cost in 0.1.10

Compared with 0.1.9 on a Ryzen 9 9950X3D and RX 7900 XTX. Each preset used the same fixed chapter 2 walk at 3840×2160 output. Three interleaved runs per build, eight warmup and 32 measured frames each. No virtual sun, frame generation, FSR, VSync, validation, readback or concurrent build. Each column reports the median of the three run means; FPS is computed from mean frame time per run. These short runs do not measure sustained gameplay.

|Preset and internal size|FPS before → after|Main GPU ms|Guide ms|World ms|Frame minus GPU ms|
|---|---:|---:|---:|---:|---:|
|Balanced, 2573×1447|54.06 → 90.00|17.967 → 9.747|7.483 → 4.693|9.664 → 4.291|0.537 → 1.364|
|Quality, 3187×1793|13.28 → 24.10|74.556 → 40.832|40.380 → 25.648|33.196 → 14.298|0.723 → 0.666|
|Performance, 1920×1080|85.43 → 89.40|11.386 → 6.112|4.448 → 2.754|6.203 → 2.647|0.321 → 5.080|

The renderer now tests opaque world depth before tracing expensive lighting on surfaces hidden by later draws. Alpha tests and blended depth writers still respect draw order. Preset resolutions, samples and bounces are unchanged. Nine separate 4K-output images from Balanced, Quality and sunlit Quality matched 0.1.9 pixel for pixel. So did all 121 walking, lab and reference images. All 24 stopped-camera pairs had zero changed pixels.

**Tradeoff:** keeping frequently accessed scene tables in CPU-visible video memory used about 91 MiB more device-local memory on this system. The HUD no longer uploads scene geometry and ray tables again. Even so, CPU upload time on Balanced rose from 0.775 to 1.421 ms and recording the two lighting passes cost about 0.51 ms more. Balanced and Performance now wait only about 0.05 ms for a free frame slot; acquisition and presentation together took about 0.03 ms. Their similar FPS reflects a host limit, not equal GPU cost. Quality still waited 29.97 ms for the GPU.

With the virtual sun enabled, one additional matched run per build measured 36.39 → 65.32 FPS on Balanced and 9.15 → 16.16 FPS on Quality. These are controls, not three-run medians.

## CPU and presentation timing

Ryzen 9 9950X3D, chapter 2 street, 3840×2160 output, eight warmup and 32 measured frames per run. No sun, VSync, frame generation or FSR unless noted. Compare the same fixed walk without validation, readback or concurrent builds. Performance figures are medians of three serial run means. Controls are single runs, not sustained frame pacing measurements.

|Configuration|FPS before → after|Frame ms after|GPU ms after|Frame slot retirement ms after|
|---|---:|---:|---:|---:|
|Performance, 1080p internal|72.56 → 85.34|11.718|11.378|1.932|
|Performance, 720p internal|72.28 → 102.87|9.721|8.916|0.045|
|Performance, 1080p with RT off|83.96 → 134.51|7.435|6.713|0.050|
|Balanced|54.14 → 54.30|18.418|17.946|8.515|
|Quality|13.27 → 13.32|75.057|74.273|63.171|
|Performance, FSR Ultra Performance|53.34 → 61.24|16.330|15.771|1.683|

The 1080p runs went from 72.56 / 72.65 / 71.96 to 85.37 / 85.34 / 85.34 FPS. The median gap between frame time and main GPU time fell from 2.294 to 0.339 ms. Acquisition plus presentation took 0.033 ms before and 0.034 ms after. GPU and CPU work overlap: the gap is **not** a CPU timer or a measure of scanout latency.

The original CPU limit persisted at 720p even though GPU time fell from 11.488 to 9.183 ms. Avoiding redundant vertex hashing and scene preparation reduced geometry time from 4.878 to 3.215 ms. Projecting unchanged shadows cost another 2.26 ms per frame. Reusing those meshes while their inputs and level match freed enough CPU time for the 1080p run to wait on the GPU. Balanced and Quality were already GPU-limited.

The benchmark advances the game by 1/30 second per frame, so it does not measure the mix of simulation ticks seen at higher draw rates. A separate CPU-only chapter 2 movement check at 85 Hz compared forced shadow rebuilds with normal reuse. Median update time fell from 2.444 to 0.291 ms on frames with a movement tick (114 per case), and from 2.359 to 0.209 ms between ticks (202 per case). The same split at 72 Hz saved about 2.15 ms in both groups. Shadow projection runs on each draw, not just on simulation ticks.

`PUSU_FRAME_LOG=<csv>` writes one row per presented image, including each frame-generation midpoint: present time, loop and movement-tick counts, mouse counts received and consumed, drawn yaw, pitch, camera and player positions, and the time spent in the media and game updates. `PUSU_CAMERA_DRIVE="yaw=<mouse counts/s> turn=<s> walk=<s> hz=<cap> settle=<frames>"` waits until the player is controllable, feeds whole mouse counts at a constant rate, then holds forward and quits; `hz` caps the loop without vsync. `checks/camera_smooth.py OUT.json RUN_DIR... [--fifo HZ] [--plot DIR]` turns the logs into per-image yaw-rate and walking-speed variation. Generated rows carry the halfway camera, which is what the interpolated image shows.

### Camera smoothness

The game polls the mouse and moves on fixed 33 ms ticks, as the original does (0043e230 inside the movement loop of 00431c90; 00435ed0 interpolates positions only). Release 0.2.1 drew the view only from those ticks, so a turn advanced in 3.2 degree steps and at 240 Hz seven of eight images repeated. Drawing now turns the view and the player model by what the next poll will apply and places actors at the exact frame time; the game state is untouched (`check_camera_smooth` compares the logical views, random state, actors, camera and mouse filter with the drawing switched off). With frame generation the real image is presented by a pacing thread half a native interval after the generated one.

Measured with a constant scripted turn (300 counts per second, about 97 degrees per second) in a private KWin at 640×360, chapters 1 and 2, OpenGL and Vulkan with and without FSR upscaling and frame generation. The yaw-rate variation is the coefficient of variation of each presented image's yaw step divided by its present interval (0 is perfectly smooth):

|Mode|0.2.1|Now|
|---|---:|---:|
|Vulkan, 60 Hz FIFO|0.997|0.080|
|OpenGL, 144 Hz cap|1.868|0.138|
|OpenGL, 240 Hz cap|2.462|0.261|
|Vulkan + FSR, 240 Hz cap|1.522|0.135|
|Vulkan + FSR + generation, 240 Hz cap|0.249 at 47 images/s|0.174 at 132 images/s|

Images without any turn fell from 50–85% to 0 in every mode. The remaining variation is the scripted mouse's whole counts (1 or 2 per image at 240 Hz) and the virtual display's present timing; with fractional input the headless check measures 0.005–0.013 at 60, 144 and 240 Hz, and a 240 Hz frame-generation capture moves 2.96–2.99 pixels per image against 0 or 12 before. Loop time is unchanged within noise (Vulkan without generation, three runs each: median 6.4–8.4 ms before, 7.9–8.5 ms after; OpenGL 1.61–1.62 against 1.57–1.64 ms; GPU 4.42 against 4.50 ms). Frame generation with VSync off no longer halves the rate (loop 35–37 ms before, 13.8–13.9 ms after).

`checks/camera_strip.py BUILD DATA OUT strip|time --settings-base settings.ini` repeats this on any build, including 0.2.1: `strip` reads back every presented image of a fixed-clock turn and writes a frame strip, 240 and 30 fps videos and the image motion; `time` logs loop time under the same turn.

`PUSU_GPU_CSV` records host wall times separately from GPU timestamps. `cpu_loop_ms` spans the previous present return to renderer entry and is blank without a matching previous frame. `cpu_retire_ms` includes waiting for the frame slot and resetting it. `cpu_acquire_ms` includes image waits; `cpu_submit_ms` and `cpu_present_ms` time submission and presentation on the host. The other `cpu_*_ms` columns cover resource preparation, command recording and time before present. For a CPU control, add `--rt-off` to the replay benchmark below; it retains the preset's internal resolution and post-processing settings.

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

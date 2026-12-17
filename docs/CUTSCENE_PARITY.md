# Cutscene camera parity

## Reported problem
In Sur içi (chapter 3, level `surlar_3`) the opening cutscene showed the inside of a wall and the empty space outside the map instead of the shot.

## How cutscenes choose a camera
A level script starts a cutscene with `enter_cinematic`. That call blocks the player camera and hides the HUD. It does not choose a view by itself.

When a PKA clip has a track whose name contains `camera_`, `play_keyframe_anim` animates the scene entity of that name. After 125 ms the renderer switches to that entity. The clip's end restores the previous camera. The Surlar clips with a camera are `anm_first_anim` (camera_2), `anm_taxi_01` (camera_5) and `anm_fatih_aylin_tel` (camera_1001) in `surlar_1`, `anm_surlar2_mistik_camera` (camera_1978) in `surlar_2` and `anm_fatih_taxi_leave` (camera_1001) in `surlar_4`.

A cinematic without such a clip keeps showing the player camera, frozen where it was when the cinematic began. The Sur içi opening is this kind: `before_first_rendered_frame` calls `enter_cinematic`, opens the black screen after 3 s, plays the men's conversation and only calls `exit_cinematic` at 24.5 s.

## What the survey found before the fix
`checks/cutscene_camera.py` builds a separate test driver. It runs a chapter on a fixed 1/30 s clock, can call the authored cutscene functions, and logs the camera on every frame of a cinematic. It flags a frame when the eye is inside solid brushes, outside every visible cluster, at the world origin, or when most view rays hit back faces, nothing, or geometry closer than twice the near plane. Flagged frames and every second of a cinematic are captured.

- `surlar_3`, 0 to 24.5 s: the camera sits at the world origin, facing +X, inside solid brushes (cluster -1). The screen is black only for the first 3 s, so the wall is visible for 21.5 s. This is the reported shot.
- `surlar_1` 0 to 1.1 s, 51.0 to 53.1 s and 71.0 to 74.0 s, and the first second of `laboratuar` after `surlar_4`: the same origin camera, but always behind an authored black screen.
- All authored camera tracks in the Surlar levels (the intro, the taxi, the phone call, the mystic door and the taxi leaving) stay inside open space. No frame of them was flagged, in Vulkan or OpenGL.
- The other chapter openings and white-room levels show the same origin camera at their start. It is hidden by a black or white screen everywhere except one visible flash: in `beyaz_oda_askeri_us_1`, at 13.7 s, the origin view shows for about 130 ms between the end of `anm_merdivenden_cikma` and the start of `anm_cave_pass`. A clip's camera takes over only after 125 ms, and the camera it falls back to was never placed.
- In the same level, `anm_cave_pass` (camera_29) flies through an open, dark gap under the floating floor for about 4 s (15.3 to 19.3 s), where the BSP has no visible cluster. The frames show the dream room's platforms from below and look authored; they were not compared with the original.

## Root cause
The original creates one main camera at startup (`00432b29`..`00432b6d`: field of view 90, near plane 4, far plane 20000, 0.75 aspect factor). A level load binds it to the player without placing it (`00435e31`..`00435e3f`, `0041f5a0`).

Each main-loop pass of the original then runs, in this order:
1. the pending level load (`00431cf4`..`00431cfe`);
2. the movement ticks that are due, none on the first pass after a load (`00431d4d`..`00431d78`);
3. timed script events;
4. the world update `00435ed0`, which ends with `0041f780`. Unless the camera is blocked (`004a6020`, set by `enter_cinematic` at `0042822d`), `0041f780` places the camera behind the player (`0041ef40`) and writes it into the main camera;
5. the draw `00432f50`, which calls `before_first_rendered_frame` once after a load (`00432f84`..`00432f9e`) and only then draws.

So in the original the camera is placed behind the player once before the opening script can block it. The Sur içi conversation is shown from behind Fatih at his start position.

The port calls `before_first_rendered_frame` inside `Game::update` before it publishes the player camera (`actors_.camera(...)`). `enter_cinematic` therefore blocks the camera before its first placement, and the view stays at the main camera's creation frame, the world origin.

## Fix
The first update after a level load now publishes the player camera before it calls `before_first_rendered_frame`, as `0041f780` does before the draw. Every later update keeps its previous order, so gameplay framing is unchanged. The Sur içi conversation is now shown from behind Fatih at his start position in the wall passage, frozen until `exit_cinematic` at 24.5 s.

The same placed view replaces the origin camera in the other gaps. The `beyaz_oda_askeri_us_1` flash at 13.7 s now shows Fatih in the white-room corridor. Every authored camera frame captured before and after the fix is pixel-identical on both renderers: 27 `surlar_1` frames, 7 `surlar_4` frames and 13 `beyaz_oda_askeri_us_1` frames per renderer.

After the fix the survey flags no Surlar frame on Vulkan or OpenGL. Two flagged runs remain, and both match the original data:
- `beyaz_oda_askeri_us_1`, 15.3 to 19.3 s: the authored `anm_cave_pass` gap described above.
- `bitis_demosu_2013`, 0.1 to 0.2 s and 1.2 to 5.2 s: the player stands with the wall behind him, so the placed camera ends inside it. These frames show no scene: the first is a uniform gray loading frame, the rest are fully covered by the authored white screen `shd_parlak_ekran_20`.

## Regression check
`check_cutscene_camera` (CTest `cutscene_camera`, run with `PUSU_ASSET_ROOT` set to an original asset root) replays the Surlar cutscenes, every chapter opening and the white rooms without a window on the fixed 1/30 s clock. It fails when a cinematic camera sits at the world origin. It also fails when the camera is inside solid brushes or outside the visible BSP, except for the two runs listed above. With the old order it fails on `surlar_1` (188 frames) and `surlar_3` (735 frames). With the fix it checks 15,742 cinematic frames without a failure in about a minute.

## Ruled out
- Field of view and aspect: the projection uses the original 90 degree reference with the same 0.75 factor. Wider screens add width (Hor+). The surveyed authored shots show no unbuilt set edges.
- Near plane: 4 units, as in the original. No authored Surlar frame came within twice the near plane of a brush.
- Keyframe space and interpolation: the authored tracks stay inside open space for their whole length, apart from the white-room gap above.
- Camera collision: the original skips its whole camera step (`0041f780`) while the camera is blocked, so a frozen camera is never pushed out of walls. Authored cameras are keyframed scene entities. The port does the same.

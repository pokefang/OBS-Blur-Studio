# Power Blur for OBS Studio

Two video filters:

- **Power Blur** (`power_blur_filter`) blurs a source, a whole scene, or only the layers beneath a chosen layer, through a DaVinci Resolve style power window.
  - **Blur type:** Gaussian or Directional (motion style, with an angle).
  - **Blur amount:** 0 to 100 px. Stays fast at large amounts (see [Performance](#performance)).
  - **Power window:** rectangle (with corner roundness) or circle/ellipse, with center, size, rotation, inner and outer feather, and Blur outside the shape. Off blurs the whole frame. Blurring outside the shape gives a blur vignette.
  - **Setup outline:** shows the window edge, its feather rings and its center while you adjust it, and stays off the live picture.
- **Power Key** (`person_key_filter`, macOS) removes the background around a person without a green screen, with a person matting model, and follows you about 2 frames behind. See [Power Key](#power-key-macos). It was called Person Key; its id and settings are unchanged, so saved scenes keep it.

The settings of both, in the order they show, are under [Settings, in order](#settings-in-order).

Earlier versions also had Depth Blur and Depth Key, driven by a depth model. They are removed; Power Key covers keying out a person, and `docs/*research*.md` keeps the notes on them.

Status: prelaunch. See [Verification](#verification).

## Install on macOS

Build against the OBS version you run. Checked against the libobs headers of OBS 33.0.3 and of the current `master`.

1. Quit OBS.
2. Copy `obs-power-blur.plugin` into `~/Library/Application Support/obs-studio/plugins/` (create the `plugins` folder if it is missing).
3. Open OBS. Right-click a source or scene, choose **Filters**, click **+** under Effect Filters and pick **Power Blur**.

If macOS blocks the plugin because it is not notarized, open **System Settings > Privacy & Security** and allow it, or remove the quarantine flag:

```sh
xattr -dr com.apple.quarantine ~/Library/Application\ Support/obs-studio/plugins/obs-power-blur.plugin
```

### Build from source on macOS

You need Xcode command line tools, CMake and SIMDe (`brew install cmake simde`), and an obs-studio source checkout for the libobs headers. Match the checkout to your OBS version (for example `--branch 33.0.3`).

```sh
git clone --depth 1 --filter=blob:none --sparse https://github.com/obsproject/obs-studio.git ~/src/obs-studio
git -C ~/src/obs-studio sparse-checkout set libobs frontend/api

cmake -S . -B build -DOBS_SOURCE_DIR=$HOME/src/obs-studio
cmake --build build
```

The bundle lands in `build/obs-power-blur.plugin`. With OBS installed at `/Applications/OBS.app` it links against `libobs.framework` and `obs-frontend-api.dylib` inside the app (override with `-DOBS_APP_PATH=...`). Without OBS.app it links with `-undefined dynamic_lookup`, so libobs symbols are resolved when OBS loads the plugin.

If you have an OBS development install (obs-deps, a Linux `libobs-dev` package, or an OBS build tree on `CMAKE_PREFIX_PATH`), CMake finds `libobs` itself and `OBS_SOURCE_DIR` is not needed. On Linux the plugin installs to `lib/obs-plugins` and its data to `share/obs/obs-plugins/obs-power-blur`.

Release builds are not signed or notarized yet.

The **Power Key** model (RobustVideoMatting MobileNetV3, GPL-3.0) is not in git and nobody hosts a converted copy. This script downloads the official v1.0.0 weights and the pinned source from the authors' GitHub, checks both by SHA-256, and converts them on your Mac to a 512 x 288 Core ML model, in under a minute. The next build compiles it and puts it in the bundle:

```sh
tools/fetch-person-model.sh
```

It needs Python 3.9 to 3.12. The first run makes a virtual environment with torch and coremltools in `models/.venv-stable` (about 1 GB; packages in `tools/person-seg/requirements.txt`); set `PY=/path/to/python` to use one you already have. Without the model the build still works (CMake warns), and Power Key passes the picture through and says why.

## Settings, in order

Within what OBS's filter settings allow (no tabs or columns), the most used settings come first, settings that do not apply are hidden, and the rest sit under **Show advanced settings**, a tick box that is off by default. Ticking it only shows or hides those settings: they keep working, with their values, either way. Hover a setting for a longer explanation.

### Power Blur

1. **Blur target**: This layer, All layers or Layers below.
2. **Layer**: only for Layers below. A warning shows under it if that layer was deleted.
3. **Blur amount**
4. **Blur type**: Gaussian or Directional.
5. **Blur angle**: only for Directional.
6. **Blur vignette** (button): turns the power window on as a large oval (90% by 90%, feather 25%) and blurs outside it. Keeps your blur amount and type.
7. **Spot blur** (button): turns the power window on as a small circle in the middle (20% by 35%, feather 3%) and blurs inside it.
8. **Power window** (tick box group, off): while on it shows
   1. Shape
   2. Center X, Center Y
   3. Width, Height
   4. Feather (the outer feather)
   5. Blur outside the shape
   6. A warning when the outline is set to Always, and a note while you are live.
9. **Show advanced settings** (tick box group, off; only while the power window is on):
   1. Rotation
   2. Corner roundness (rectangle only)
   3. Inner feather
   4. Outline: While adjusting, Always or Off.
10. **Reset** (button): every setting back to its default except Blur target and Layer. The Defaults button at the bottom of the Filters window resets those too.

The presets and Reset count as a change, so the setup outline shows for them as for any other change.

### Power Key

1. Status line: the model, its time per matte and how far it trails the picture.
2. **View**: Result, Matte or Overlay.
3. **Softness**
4. **Shrink / grow**
5. **Keep only the person** (tick box group, on): Fade out what is away from you, then Room around you (only with Fade out on).
6. **Safety box** (tick box group, off): Shape, Center X, Center Y, Width, Height, Feather, Move with me.
7. **Line up video with the cutout**, and under it the delay to set as your mic's Sync Offset (only while on).
8. **Show advanced settings** (tick box group, off):
   1. Edge refine
   2. Faster edges (hidden while Line up video is on)
   3. Hold back (only while Line up video is on)
   4. Rotation, Corner roundness (rectangle only) and Inner feather of the safety box (only while the box is on)
9. **Reset edges** (button): Softness, Shrink / grow, Edge refine and Faster edges back to their defaults. Everything else stays.

No setting key or default changed in this layout. The one new setting, `advanced`, only remembers whether the advanced settings are shown.

## How each Blur target works

| Target | Put the filter on | What gets blurred |
| --- | --- | --- |
| This layer | Any source, scene or group | The source the filter is on, including filters above Power Blur in its list. On a scene this is the whole scene, the same as All layers. |
| All layers | A scene or group | The whole composite of the scene. |
| Layers below… | A scene or group | Every layer beneath the chosen **Layer**. The chosen layer and everything above it are drawn sharp on top. |

On a plain source, All layers and Layers below are greyed out, and a saved setting that needs a scene falls back to This layer. The **Layer** list only shows for Layers below, lists the scene's layers top first like the Sources dock, and remembers the layer by its id, so renaming or reordering keeps the choice. If the chosen layer is deleted, a warning shows and the whole scene is blurred until you pick another one.

### How Layers below is drawn

libobs has no public call that renders one scene item, and no way to ask a scene to render only some of its items. So in this mode Power Blur does not let the scene draw itself. It takes a snapshot of the scene's items and draws them itself with a port of libobs' own item renderer (`render_item()` in `obs-scene.c`), built only on exported API:

1. Items beneath the chosen layer are drawn into a texture, blurred and masked.
2. The chosen layer and everything above it are drawn straight into the output, so their blend modes still see the layers beneath them.

What this reproduces from a normal scene render: position, rotation, scale, bounds, flips, crop, **Crop to Bounding Box**, all blend modes (Normal, Additive, Subtract, Screen, Multiply, Lighten, Darken), the sRGB Off blending method, scale filters (Point, Bicubic, Bilinear, Lanczos, Area), nested scenes, groups, HDR colour space conversion, and each source's own filters.

## Power window

- **Center X / Y:** percent of the frame width and height.
- **Width / Height:** percent of the frame width and height. 50 by 50 on a 16:9 frame is a wide ellipse; set the height higher for a circle.
- **Rotation** (advanced): degrees, positive turns clockwise like OBS source rotation.
- **Corner roundness** (advanced): rectangle only, percent of the shorter half side.
- **Feather** and **Inner feather** (advanced): percent of the shorter side of the frame. Like Resolve's outside and inside softness, the blur is full at the inner ring and gone at the outer ring, with the shape edge between them.
- **Blur outside the shape:** blur outside the shape instead of inside (it was called Invert).
- Unchecking **Power window** blurs the whole frame and hides the shape settings.

### Outline

Under Show advanced settings. It draws a light line with a dark halo, so it reads on bright and dark footage:

- a solid line on the shape edge,
- dashed lines on the inner and outer feather rings (only when that feather is set),
- a small cross at the center, turned with the shape.

| Outline | When it shows |
| --- | --- |
| While adjusting (default) | Shows when you change any setting (window or blur), stays for 2 seconds after the last change, then fades out over about half a second. Closing the filter's settings hides it at once. Just opening the settings does not show it. Hidden while OBS is live, see below. |
| Always | All the time, including on stream and in recordings. A warning says so when you pick it. |
| Off | Never. Use it to judge the final look with the settings open. |

**Live means** streaming, recording (also while paused), replay buffer or virtual camera is running. While live, While adjusting hides the outline on any source that is in Program. A source that is only in the Studio Mode preview, or not in Program at all, still shows it, so you can set up the next shot while live. The settings show a note when you open them live.

Line width follows the size of the filtered frame (one unit per 540 px of its shorter side), so it looks the same wherever the frame is shown fitted to a view, such as the Filters window or a full canvas preview. A filter cannot know how large a view draws it, so a small source in a large canvas shows thinner lines.

Older settings with **Show mask overlay** checked open as Outline: Always, unchecked as While adjusting.

## Performance

- **Gaussian:** the image is halved up to five times until the remaining blur is about 3 px, blurred with a separable Gaussian there, then scaled back up with a tent filter. Cost stays roughly flat from 10 px to 100 px: at most 5 down passes, 2 blur passes and 5 up passes, most of them on small textures. The small extra blur the down and up passes add is subtracted from the Gaussian so the total stays close to the setting.
- **Directional:** two passes of 16 taps at full resolution. The first pass uses a fine step and the second a step 16 times larger, which together give an even 256 position line for 32 texture reads per pixel.
- Blurring happens in linear light on premultiplied alpha, so transparent edges do not darken.

## Power Key (macOS)

Removes the background around a person without a green screen, with a person matting model, [RobustVideoMatting](https://github.com/PeterL1n/RobustVideoMatting) MobileNetV3 (GPL-3.0). It knows what a person is, so it does not keep the desk or the wall you lean on, and it follows you about 2 frames (67 ms at 30 fps) behind the picture. The output is premultiplied with real alpha. Needs `tools/fetch-person-model.sh` (see [Build from source](#build-from-source-on-macos)). It was called Person Key; the filter id `person_key_filter` and its setting keys are unchanged, so scenes saved before keep it with their settings. A filter you added before keeps the name it was given in the Filters list until you rename it.

| Setting | What it does |
| --- | --- |
| View | Result, Matte (kept white, removed black) or Overlay (the picture with the removed part darkened in red). |
| Keep only the person | On by default. Keeps the parts of the cutout that belong to you and drops stray bits the model takes for a person: a curtain, a drawer front, a chair back, a poster. Uses Apple's built in face and body detection (Vision); nothing is downloaded. |
| Fade out what is away from you | Inside Keep only the person, on by default. Follows your head, shoulders, body and arms and fades the cutout out away from them. |
| Room around you | How much space around you stays in, 25% to 300% (default 100%). Raise it if a hand or a held object gets cut off; lower it to drop more of what is right next to you. |
| Safety box | Off by default. A power window shape (rectangle or ellipse, center, size and feather; rotation, roundness and inner feather under Show advanced settings, the same as Power Blur's): anything outside it is always removed. A backstop for a spot the cutout keeps picking up. |
| Move with me | Inside Safety box, off by default. The box moves as you move, keeping the place you set it up in relative to you. |
| Softness | Feathers the edge over this many pixels (0 to 32, default 1.5). |
| Shrink / grow | Moves the edge in (positive) or out (negative) by this many pixels. |
| Edge refine | Advanced. How closely the edge follows outlines in the picture instead of the model's coarse cutout (default 100%). |
| Faster edges | Advanced, off by default. Fits the edge on the frame the cutout was made from and moves it onto the current picture: about 0.8 frames behind instead of 2, but an edge moving fast can look see-through. Hidden while Line up video is on. |
| Line up video with the cutout | Off by default. Holds the picture back by the time the cutout takes (2 frames, 67 ms at 30 fps, on an M4) and shows each frame with the cutout made from that very frame, so a moving hand stays inside the cutout. See [Line up video](#line-up-video-with-the-cutout). |
| Hold back | Advanced, with Line up on: Automatic (default) or 1 to 5 frames. |

How it works:

- The model runs on its own thread on a 512 x 288 copy of the frame, read back one frame later, so the render thread never waits for it: 3 to 5 ms per matte on the Neural Engine of an M4 (wherever Core ML picks on a Mac without one). It runs on every video frame, with no rate limit (at 60 fps that is 60 mattes a second, still under a third of the Neural Engine's time at 3 to 5 ms each); a cap at 30 a second would show every other frame's matte a frame late at 60 fps, so there is none. It is recurrent (it remembers the last frames), and starts a new sequence on a scene cut (a big change in a small thumbnail between frames) or after a 2 second pause.
- The matte is refined to full resolution with a colour guided filter (He, Sun and Tang, the fast version): fit at 512 x 288 on the small frame, applied to the full picture, in sRGB encoded colour. A colour guide, not grey, keeps a dark cap apart from a dark room.
- Keep only the person runs on the small matte on the model's thread (`src/subject-lock.c`), about 1 ms:
  - The person tracker (Vision upper body boxes, faces and body pose, about 8 ms, on its own thread beside the model) finds the main person: the biggest, and the same one as before when it is still there. Around them it draws a soft zone over head, shoulders, torso and arms, widening below the shoulders and open to the bottom of the frame, and the matte fades out away from it. The tracker runs a frame or two behind the matte, so the zone leaves room for that. When nobody is found (turned away, covered) the zone holds for half a second, then relaxes to the whole frame over 1.5 seconds.
  - The matte is split into connected regions. A region stays when it holds the person's face, chest or a pose joint, or for about a second when it was kept before and sits in the zone (a hand the pose missed). Without the tracker the biggest region stays. Islands go. Kept regions keep a few pixels around them, so their soft edges stay.
  - No popping: matte that was already there and is newly kept (something touching you) fades in over a few frames, and a region that is dropped fades out as a whole over a few frames, even while it moves. Matte that is new this frame (your own edge moving) is kept at once, so the lock adds no lag: measured 1.95 to 1.98 frames behind with it and without it.
- Shrink / grow and Softness blur the matte with a box blur and cut the resulting ramp at a level, so the edge moves and feathers by exact pixel amounts.
- Power Keys on the same source share one model, so it runs once per frame, each with its own subject lock. Only the first to draw each video frame reads the frame back for the model. The status line says when the model is shared.

Measured on an Apple M4, OpenGL, through libobs (`tools/person-e2e/run.sh ... lag`, a 1280 x 720 sequence of a person sliding left and right at 360 px a second, then a cut to the mirror image; `tools/person-seg/measure.py`):

| Setup | Behind while moving | Frames to recover from a cut (50%, 90%) |
| --- | --- | --- |
| Power Key, defaults | 1.95 to 1.98 frames | 2, 2 |
| Power Key, Keep only the person off | 1.95 to 1.97 frames | 2, 2 |
| Power Key, Keep only the person without the zone | 1.95 to 1.98 frames | 2 to 3, 2 to 3 |
| Power Key, Faster edges | 0.79 to 0.85 frames | 2, 2 |

Ranges are over separate runs, each figure the lower and higher of the right and left moves. The test renders once per tick of OBS's video thread, as OBS does; an earlier version paced itself on its own clock, drifted against the video frame time, and measured 2 or 3 frames at random. Render thread time per frame stayed under 14 ms (median about 1 ms) in these runs.

Containment (`tools/person-e2e/run.sh ... contain`, a `tools/person-seg/make_contain_seq.py` sequence: you hold still while a smaller copy of your head and shoulders, then a tall patch of your own skin and shirt texture, slides in from the side until it touches you, holds, and slides away; `tools/person-seg/contain-measure.py`). Matte on the distractor while it is away from you, and on you:

| Setup | Lookalike, away | Patch, away | You (1 is whole) |
| --- | --- | --- | --- |
| Keep only the person off | 0.85 | 0.09 | 1.00 |
| Keep only the person, no zone | 0.03 | 0.00 | 1.00 |
| Defaults | 0.03 | 0.00 | 1.00 |

### Line up video with the cutout

The cutout always trails the picture a little: the model needs the frame first. Normally the filter shows the newest picture with the newest cutout, made about 2 frames earlier, so a fast hand pokes out of its cutout at the leading edge and leaves a gap behind. With **Line up video with the cutout** the filter keeps the last few frames, shows the frame the newest cutout was made from, and fits the cutout's edge on that same frame. Picture and cutout then match exactly, and the whole video runs a fixed few frames late.

- **Set your audio to match.** The status line under the option shows the delay, for example "Video held back 67 ms (2 frames)". In OBS open Edit > Advanced Audio Properties and set your mic's Sync Offset to that number, so your voice stays in sync with your lips. The delay does not change while you stream.
- **Automatic** starts at 2 frames, watches how old the cutout is when it is shown for a second (after a second to warm up), and settles on the age it reaches nearly every frame. From then on it stays fixed, and only steps up one frame (once, logged) if cutouts keep arriving too late for the held back frame. Frames the model skips while busy do not count; those frames show the cutout made just before. Pick 1 to 5 frames to set it yourself.
- **Never stale:** after a pause in rendering, a scene cut, a model switch or a change of size, only frames from the last few frame times are shown, never an old one, and the delay builds back up over a few frames. A picture whose cutout is not there yet shows with the newest one made before it.
- **Memory:** the held frames live on the GPU, 7 full frames of the source at its own format: about 58 MB at 1920 x 1080 (8 bit), 232 MB at 3840 x 2160, twice that for 16 bit (HDR) sources. Plus 8 small cutouts with their small frames, about 7 MB.

Measured through libobs on an Apple M4 (`tools/person-e2e/run.sh ... align <sequence>`, then `tools/person-seg/align-measure.py`). The script works out which input frame each output picture is by matching its pixels (every frame has fresh noise, so the match is exact), then how many frames the alpha is off from that frame's true outline:

| Setup | Picture held back | Cutout off its picture while moving |
| --- | --- | --- |
| Power Key, Line up on (3 runs, person sliding at 360 px a second) | 2 frames | 0.00 to 0.02 frames |
| Power Key, Line up off (same runs) | 0 frames | 1.95 to 1.99 frames |
| Power Key, Line up on, hand speed (1080 px a second) | 2 frames | 0.00 frames |
| Power Key, Line up off, hand speed | 0 frames | 2.00 to 2.01 frames |

In each run 1 to 5 of about 236 frames measured a frame more or less of delay, with or without the option (the test's own timing). Render thread time stayed under 7 ms per frame with the option on.

Power Key limits (first pass):

- Something that touches you and sits inside the zone joins you: in the test the lookalike, pressed against your head, is kept while it touches (0.67) and fades out about a second after it moves off. The Safety box can cut such a spot for good.
- The main person is the biggest one Vision finds. A second person who is bigger, or nearer, takes over, and only one person is kept.
- The edge follows the guided filter's 512 x 288 fit: fine hair comes out soft, and a background close to your colour (dark cap against a dark room) can leave a faint rim. A little Shrink / grow hides it.
- Depth is not used to drop things far behind you. A depth model would add its own 3 or more frames of lag and a second model on the Neural Engine, which is the opposite of what the Power Key is for.
- Faster edges makes a fast moving edge see-through for a frame or two, which is why it is off.
- Line up video delays the whole picture, so audio needs the matching Sync Offset by hand.
- macOS only (Core ML and Vision).

## Known limits

These Power Blur limits apply to **Layers below** only, because of the manual item rendering described above. This layer and All layers use the normal filter path and have none of them.

- **Show and hide transitions** on scene items do not play. Items appear and disappear at once.
- **Filters above Power Blur** in the scene's own filter list are skipped (filters below it still apply), because the scene's normal render is bypassed.
- **Housekeeping the scene normally does while rendering** is done another way or not at all:
  - When a source changes size (text, browser sources, a camera changing resolution) Power Blur refreshes that item's transform itself. The same for items inside groups.
  - A **group's own bounding box** is not resized when items inside it change, until the scene renders normally again (switch the target or remove the filter).
  - If the **canvas resolution** changes, item positions update the next time each item is touched, or after switching the target away and back.
  - Items whose source was **deleted** are skipped, but the scene only lets go of them, and frees them, the next time it renders normally.
- A small sub-pixel sampling tweak libobs applies to unscaled items (`texcoords_centered`) has no public setter, so pixel art at exactly 1:1 may sample slightly differently.
- The layer is stored by scene item id. Duplicating the scene gives the copies new ids, so pick the layer again in the copy.

General limits:

- **Outline and live detection** use the OBS frontend: stream, recording, replay buffer and virtual camera. Outputs that other plugins start on their own (for example NDI or extra RTMP outputs) are not seen, so While adjusting can still show the outline on them. Use Off when such an output is running.
- The outline is part of the filter's picture. libobs has no way to draw something only on the preview, which is why it hides instead while live.

- The scRGB (`GS_CS_709_SCRGB`) colour space is not requested. Sources in it are converted to extended 709 by OBS first, which is what the built-in filters do too.
- The ellipse uses a close approximation of the distance to its edge, so feather rings on very stretched ellipses are slightly uneven in width.

## Verification

What has been checked so far, on macOS arm64:

- **C:** `clang -fsyntax-only` with `-Wall -Wextra -Wshadow -Wconversion -Wmissing-prototypes` against the libobs headers of OBS 33.0.3 and obs-studio `master`: no warnings. CMake builds the `.plugin` bundle linked against `/Applications/OBS.app` (OBS 33.0.3), with no warnings.
- **Shaders:** `tools/effect-check/check.sh /path/to/obs-studio` builds a harness from the real libobs effect parser and OpenGL shader translator, parses each `data/effects/*.effect` exactly as OBS does, then compiles every stage with `glslangValidator`: the GLSL OBS runs on macOS and Linux, and an approximation of the Direct3D 11 HLSL OBS runs on Windows (glslang's HLSL front end, not Microsoft's fxc). Needs `brew install glslang simde`, and a checkout with `libobs`, `libobs-opengl` and `deps/glad`.
- **In OBS:** the blur was tried in OBS 33.0.3 on macOS. The setup outline has not been tried in OBS yet.
- **Load:** `tools/person-e2e/run.sh <plugin> <image> <out> load` starts libobs from OBS.app headless (OpenGL, its own config folder), loads the built plugin and checks that Power Blur and Power Key register and the depth filters do not, that settings saved by earlier versions (every key off its default) load unchanged, which settings show by default, with each group on and with Show advanced settings, and that the preset and reset buttons set what they should.
- **Power Key:** `tools/person-e2e/run.sh <plugin> <image> <out> still` keys a still with each view and with the lock off, Faster edges, Edge refine off and a safety box. `... lag <sequence>` plays a `tools/person-seg/make_person_seq.py` sequence through the Power Key (lock on, off, regions only, Faster edges), keeps every matte and prints render thread times; `tools/person-seg/measure.py <sequence> <out>/<setup> ...` gives lag, cut recovery and flicker. `... align <sequence>` plays it through the Result view with and without Line up video, keeping colour and alpha; `tools/person-seg/align-measure.py <sequence> <out>/<setup> ...` gives the picture delay and how far the cutout is off its picture. `... contain <sequence>` plays a `tools/person-seg/make_contain_seq.py` sequence with the lock off and on; `tools/person-seg/contain-measure.py <sequence> <out>/<setup> ... --sheet sheet.png` scores leakage and coverage and saves a contact sheet. The settings layout has not been tried in the OBS app yet.
- **Subject lock:** `tools/subject-lock-test/run.sh` builds `src/subject-lock.c` alone and checks that a separate region a few pixels from the person is dropped (not held up by the person's own soft edge), and that a region that was kept with the person fades out over several frames as it slides away rather than vanishing in one.
- **Not yet checked:** the Windows build.

## Layout

```
CMakeLists.txt            build, packaging (.plugin bundle on macOS)
cmake/obsconfig.h.in      stand-in for the header an OBS build generates
src/plugin-main.c         module entry, registers the filters
src/power-blur-filter.c   the filter: settings, properties, render passes
src/scene-items.c/.h      Layers below: draws scene items like libobs does
src/live-state.c/.h       knows when OBS is streaming, recording or similar
data/effects/power-blur.effect   shaders (down, up, Gaussian, directional, composite, outline)
data/effects/power-window.inc    power window shape, shared by Power Blur and the Power Key's safety box
data/effects/person-key.effect   Power Key shaders (model input, guided filter, key)
src/person-key-filter.c   Power Key: settings, render passes
src/person-matte.c/.h     colour guided filter from the small person matte to full resolution
src/frame-delay.c/.h      holds the picture back to line it up with its matte
src/subject-lock.c/.h     keeps the person matte on the main person: zone and connected regions
src/person-track.m/.h     Apple Vision person tracker with a plain C interface
src/power-window.c/.h     power window settings, properties and shader parameters
src/depth-input.c/.h      render thread side of the model: readback ring, matte upload ("depth" names are historical)
src/depth-share.c/.h      one model worker per source, shared by Power Keys on it
src/depth-worker.c/.h     runs the model, subject lock and tracker on their own threads
src/depth-model.m/.h      Core ML wrapper for the recurrent person matte, with a plain C interface
models/                   the person model, from tools/fetch-person-model.sh (not in git)
data/locale/en-US.ini     all interface text
tools/effect-check/       shader check without OBS
tools/person-e2e/         headless Power Key and load tests through libobs
tools/subject-lock-test/  subject lock unit test (no libobs)
tools/person-seg/         person cutout bench, model export, lag and containment sequences and scoring
preview/                  interface preview (separate work)
```

## License

GPL-3.0-or-later. See `COPYING`.

The Power Key runs RobustVideoMatting, which is GPL-3.0, so the whole plugin is GPL-3.0-or-later. Parts of `src/scene-items.c` follow `libobs/obs-scene.c` (GPL-2.0-or-later, which allows GPL-3.0). The model is not part of this repository: the fetch script downloads the original weights from their authors and converts them on your Mac.

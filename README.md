# Power Blur for OBS Studio

One video filter, **Power Blur** (`power_blur_filter`), that blurs a source, a whole scene, or only the layers beneath a chosen layer, through a DaVinci Resolve style power window.

- **Blur type:** Gaussian or Directional (motion style, with an angle).
- **Blur amount:** 0 to 100 px. Stays fast at large amounts (see [Performance](#performance)).
- **Power window:** rectangle (with corner roundness) or circle/ellipse, with center, size, rotation, inner and outer feather, and Invert. Off blurs the whole frame. Inverted blurs outside the shape, which gives a blur vignette.
- **Setup outline:** shows the window edge, its feather rings and its center while you adjust it, and stays off the live picture.

On macOS there are two more filters driven by a depth model: **Depth Blur** (`depth_blur_filter`), fake depth of field, see [Depth Blur](#depth-blur-macos), and **Depth Key** (`depth_key_filter`), background removal without a green screen, see [Depth Key](#depth-key-macos). A third, **Person Key** (`person_key_filter`), removes the background around a person with a person matting model instead of depth, and follows you much more closely, see [Person Key](#person-key-macos).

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

Depth Blur needs the depth model, which is not in git (about 50 MB). Fetch it once before building; the build compiles it and puts it in the bundle:

```sh
tools/fetch-depth-model.sh
```

Without it the plugin still builds (CMake warns), and Depth Blur and Depth Key pass the picture through.

The optional **Stable** depth model (see [Depth model](#depth-model-standard-or-stable)) is not downloaded ready made: nobody hosts a converted copy. This script fetches the original source and weights (both Apache-2.0, pinned and checked by SHA-256) and converts them on your Mac, in a minute or two:

```sh
tools/fetch-stable-model.sh
```

It needs Python 3.9 to 3.12. The first run makes a virtual environment with torch and coremltools in `models/.venv-stable` (about 1 GB); set `PY=/path/to/python` to use one you already have (packages in `tools/depth-quality/requirements-stable.txt`). The next build bundles the result. Without it the build still works and Stable shows greyed out as "not in this build".

The **Person Key** model (RobustVideoMatting MobileNetV3, GPL-3.0) is built the same way: this script downloads the official v1.0.0 weights and the pinned source from the authors' GitHub, checks both by SHA-256, and converts them on your Mac to a 512 x 288 Core ML model (under a minute, same Python packages and virtual environment as Stable). Nothing converted is hosted by us:

```sh
tools/fetch-person-model.sh
```

Without it the build still works, and Person Key (and Depth Blur's "Keep the person sharp") pass the picture through and say why.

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
- **Rotation:** degrees, positive turns clockwise like OBS source rotation.
- **Corner roundness:** rectangle only, percent of the shorter half side.
- **Feather inner / outer:** percent of the shorter side of the frame. Like Resolve's inside and outside softness, the blur is full at the inner ring and gone at the outer ring, with the shape edge between them.
- **Invert:** blur outside the shape instead of inside.
- Unchecking **Power window** blurs the whole frame.

### Outline

The first setting in the group. It draws a light line with a dark halo, so it reads on bright and dark footage:

- a solid line on the shape edge,
- dashed lines on the inner and outer feather rings (only when that feather is set),
- a small cross at the center, turned with the shape.

| Outline | When it shows |
| --- | --- |
| While adjusting (default) | Once you change any setting (window or blur), it stays while the filter's settings are open and goes the moment you close them. Just opening the settings does not show it. A change made with the settings closed (for example from a hotkey or script) shows it for 2 seconds, then it fades. Hidden while OBS is live, see below. |
| Always | All the time, including on stream and in recordings. A warning says so when you pick it. |
| Off | Never. Use it to judge the final look with the settings open. |

**Live means** streaming, recording (also while paused), replay buffer or virtual camera is running. While live, While adjusting hides the outline on any source that is in Program. A source that is only in the Studio Mode preview, or not in Program at all, still shows it, so you can set up the next shot while live. The settings show a note when you open them live.

Line width follows the size of the filtered frame (one unit per 540 px of its shorter side), so it looks the same wherever the frame is shown fitted to a view, such as the Filters window or a full canvas preview. A filter cannot know how large a view draws it, so a small source in a large canvas shows thinner lines.

Older settings with **Show mask overlay** checked open as Outline: Always, unchecked as While adjusting.

## Performance

- **Gaussian:** the image is halved up to five times until the remaining blur is about 3 px, blurred with a separable Gaussian there, then scaled back up with a tent filter. Cost stays roughly flat from 10 px to 100 px: at most 5 down passes, 2 blur passes and 5 up passes, most of them on small textures. The small extra blur the down and up passes add is subtracted from the Gaussian so the total stays close to the setting.
- **Directional:** two passes of 16 taps at full resolution. The first pass uses a fine step and the second a step 16 times larger, which together give an even 256 position line for 32 texture reads per pixel.
- Blurring happens in linear light on premultiplied alpha, so transparent edges do not darken.

## Depth Blur (macOS)

Blurs what is near or far, like a shallow depth of field, from a depth map that Apple's Core ML build of [Depth Anything V2 Small](https://huggingface.co/apple/coreml-depth-anything-v2-small) (Apache-2.0) works out from each frame. Put it on a camera, any source or a scene.

| Setting | What it does |
| --- | --- |
| View | Result, Depth map (near white, far black: what the model sees) or Focus zones (the depth map with the sharp part in green). |
| Focus | Nearest subject (default: everything from the nearest thing to the subject stays sharp, good for a face cam), Center of the frame, or Manual. |
| Focus distance | Manual only. 0% is the nearest thing in the frame, 100% the farthest. |
| Focus range | How far either side of the focus distance stays fully sharp. |
| Falloff | How far past the range the blur takes to reach Max blur. |
| Max blur | Largest blur radius, 0 to 64 px. |
| Smoothing | Steadies depth over time against flicker; big changes still follow quickly. Set in time, so it settles as fast with a slower model. |
| Depth model | Standard (default) or Stable. See [Depth model](#depth-model-standard-or-stable). |
| Run the model on | Neural Engine (default), GPU or Automatic. Standard only: Stable always runs on the GPU, so the choice is hidden. |
| Keep the person sharp | Off by default. Runs the Person Key's person model too (shared with a Person Key on the same source) and keeps everything it cuts out sharp, outline included. Depth then only shapes the blur behind you. |
| Line up video with the cutout | With Keep the person sharp, off by default. As in the Person Key: holds the picture back so the sharp outline and the picture are of the same frame (3 frames, 100 ms, with both models on an M4). |

How it works:

- The model runs on its own thread at up to 30 depth maps a second, on a 518 x 392 copy of the frame. The render thread reads that copy back one frame after it asked for it, so it does not wait for the GPU or the model. Depth trails the picture by about 100 ms with Standard and 200 to 300 ms with Stable; the status line shows the measured figure.
- Depth Blur and Depth Key on the same source share one model (when Depth model and Run the model on match), so it runs once per frame. See [Sharing the depth model](#sharing-the-depth-model).
- Depth is relative, so each depth map is stretched between its 2nd and 98th percentile, and those move slowly. Focus percentages are of that range, not of metres.
- The depth map is upsampled with the full resolution picture as a guide (joint bilateral), so depth edges follow outlines instead of the model's coarse grid.
- The blur gathers a disc of each pixel's own radius at half resolution (or smaller for big blurs). A sharp subject never smears into the blurred background behind it.
- With Keep the person sharp, the person matte (refined to full resolution as in the Person Key, with its default subject lock) sets the blur radius to 0 on the person, both where the blur is gathered and in the final mix. The person's outline then follows the matte, which trails the picture by about 2 frames instead of 3 or more, and the edge no longer blurs into the room right behind you. Two models share the Neural Engine, so depth itself gets a little slower (about 25 to 40 ms per depth map instead of 23 to 29 on an M4).

Measured on an Apple M4 (`tools/depth-bench/run.sh`), 518 x 392, mean of 50 frames: Neural Engine 23.0 ms, all compute units 23.7 ms, GPU 43.9 ms, CPU only 53.4 ms. The first load on a Mac compiles the model for the Neural Engine, which takes about 6 seconds; later loads take well under a second. Until it is loaded the filter passes the picture through.

Depth Blur limits (prototype):

- Depth is a guess from one picture. Mirrors, glass, screens and flat posters can come out at the wrong depth.
- The frame is stretched to the model's 4:3 input, so very wide or tall sources lose some depth detail.
- A blurred foreground object keeps a crisp silhouette against a sharp background: the blur does not spread past its own edge yet.
- Changing Depth model or Run the model on loads the new model beside the old one, which keeps the depth coming meanwhile. Once loaded, the new one gets the frames too and takes over at its second depth map (its first can be of an old frame), so the depth never stands still and nothing waits. The old one stops on its own thread. The OBS log notes each switch.
- macOS only. A Windows version would need another runtime (for example ONNX Runtime with DirectML).

## Depth Key (macOS)

Removes the background without a green screen: it keeps what is nearer than a chosen depth and makes the rest transparent. The output is premultiplied with real alpha, so the keyed source composites over whatever is beneath it in the scene. Good for keeping a person plus their desk and microphone and dropping the room. Same depth model as Depth Blur.

| Setting | What it does |
| --- | --- |
| View | Result, Matte (kept white, removed black) or Overlay (the picture with the removed part darkened in red). |
| Follow the nearest subject | On by default. Keeps the cutoff a set distance behind the nearest thing in the frame, so it follows you as you move. |
| Keep behind subject | With Follow on: how far behind the nearest subject still stays. Raise it to keep a desk, chair or microphone. |
| Cutoff | With Follow off: everything nearer than this stays. 0% is the nearest thing in the frame, 100% the farthest. |
| Softness | Feathers the edge over this many pixels (0 to 32). |
| Shrink / grow | Moves the edge in (positive) or out (negative) by this many pixels (-32 to 32). Shrink a little to drop a halo of background. |
| Edge refine | How closely the edge follows outlines in the picture rather than the model's coarse grid. |
| Invert | Keeps what is far instead. |
| Smoothing | Steadies depth over time against flicker, as in Depth Blur. |
| Depth model | Standard (default) or Stable, as in Depth Blur. |
| Run the model on | Neural Engine (default), GPU or Automatic. Standard only, as in Depth Blur. |

How it works:

- A matte is worked out at full resolution from the depth map, upsampled with the picture as a guide (the same joint bilateral refinement as Depth Blur, with its colour weight set by Edge refine).
- With Softness or Shrink / grow set, the matte is box blurred on each axis. A box turns a hard edge into a straight ramp, which the output pass cuts at the level that moves the edge by exactly the Shrink / grow pixels, over a band as wide as Softness.
- The output multiplies the input by the matte, premultiplied in linear light.

Depth Key limits (first pass):

- The cutoff is relative depth, not metres, and depth is a guess from one picture: a flat cutout or a poster can read as background, and anything at the same depth as you (a wall you lean on) stays.
- The edge follows the model's 518 x 392 grid, refined only within about one depth texel. Hair and fine detail come out soft or cut. A light Shrink / grow with some Softness hides most of it.
- The matte lags fast movement by a few frames (the readback ring plus the model time), so a quick hand can clip at its leading edge.

## Person Key (macOS)

Removes the background around a person without a green screen, like Depth Key, but from a person matting model, [RobustVideoMatting](https://github.com/PeterL1n/RobustVideoMatting) MobileNetV3 (GPL-3.0), instead of depth. It knows what a person is, so it does not keep the desk or the wall you lean on, and it follows you about 2 frames (67 ms at 30 fps) behind the picture, where Depth Key trails by 3 or more. The output is premultiplied with real alpha, as in Depth Key. Needs `tools/fetch-person-model.sh` (see [Build from source](#build-from-source-on-macos)).

| Setting | What it does |
| --- | --- |
| View | Result, Matte (kept white, removed black) or Overlay (the picture with the removed part darkened in red). |
| Keep only the person | On by default. Keeps the parts of the cutout that belong to you and drops stray bits the model takes for a person: a curtain, a drawer front, a chair back, a poster. Uses Apple's built in face and body detection (Vision); nothing is downloaded. |
| Fade out what is away from you | Inside Keep only the person, on by default. Follows your head, shoulders, body and arms and fades the cutout out away from them. |
| Room around you | How much space around you stays in, 25% to 300% (default 100%). Raise it if a hand or a held object gets cut off; lower it to drop more of what is right next to you. |
| Safety box | Off by default. A power window shape (rectangle or ellipse, center, size, rotation, roundness, inner and outer feather, the same as Power Blur's): anything outside it is always removed. A backstop for a spot the cutout keeps picking up. |
| Move with me | Inside Safety box, off by default. The box moves as you move, keeping the place you set it up in relative to you. |
| Softness | Feathers the edge over this many pixels (0 to 32, default 1.5). |
| Shrink / grow | Moves the edge in (positive) or out (negative) by this many pixels. |
| Edge refine | How closely the edge follows outlines in the picture instead of the model's coarse cutout (default 100%). |
| Faster edges | Off by default. Fits the edge on the frame the cutout was made from and moves it onto the current picture: about 0.8 frames behind instead of 2, but an edge moving fast can look see-through. Hidden while Line up video is on. |
| Line up video with the cutout | Off by default. Holds the picture back by the time the cutout takes (2 frames, 67 ms at 30 fps, on an M4) and shows each frame with the cutout made from that very frame, so a moving hand stays inside the cutout. See [Line up video](#line-up-video-with-the-cutout). |
| Hold back | With Line up on: Automatic (default) or 1 to 5 frames. |

How it works:

- The model runs on its own thread on a 512 x 288 copy of the frame, read back one frame later as for depth: 3 to 5 ms per matte on the Neural Engine of an M4 (wherever Core ML picks on a Mac without one). It runs on every video frame, with no rate limit (at 60 fps that is 60 mattes a second, still under a third of the Neural Engine's time at 3 to 5 ms each); a cap at 30 a second would show every other frame's matte a frame late at 60 fps, so there is none. It is recurrent (it remembers the last frames), and starts a new sequence on a scene cut (a big change in a small thumbnail between frames) or after a 2 second pause.
- The matte is refined to full resolution with a colour guided filter (He, Sun and Tang, the fast version): fit at 512 x 288 on the small frame, applied to the full picture, in sRGB encoded colour. A colour guide, not grey, keeps a dark cap apart from a dark room.
- Keep only the person runs on the small matte on the model's thread (`src/subject-lock.c`), about 1 ms:
  - The person tracker (Vision upper body boxes, faces and body pose, about 8 ms, on its own thread beside the model) finds the main person: the biggest, and the same one as before when it is still there. Around them it draws a soft zone over head, shoulders, torso and arms, widening below the shoulders and open to the bottom of the frame, and the matte fades out away from it. The tracker runs a frame or two behind the matte, so the zone leaves room for that. When nobody is found (turned away, covered) the zone holds for half a second, then relaxes to the whole frame over 1.5 seconds.
  - The matte is split into connected regions. A region stays when it holds the person's face, chest or a pose joint, or for about a second when it was kept before and sits in the zone (a hand the pose missed). Without the tracker the biggest region stays. Islands go. Kept regions keep a few pixels around them, so their soft edges stay.
  - No popping: matte that was already there and is newly kept (something touching you) fades in over a few frames, and a region that is dropped fades out as a whole over a few frames, even while it moves. Matte that is new this frame (your own edge moving) is kept at once, so the lock adds no lag: measured 1.95 to 1.98 frames behind with it and without it.
- Shrink / grow and Softness work as in Depth Key.

Measured on an Apple M4, OpenGL, through libobs (`tools/depth-e2e/run.sh ... person lag`, a 1280 x 720 sequence of a person sliding left and right at 360 px a second, then a cut to the mirror image; `tools/person-seg/measure.py`):

| Setup | Behind while moving | Frames to recover from a cut (50%, 90%) |
| --- | --- | --- |
| Person Key, defaults | 1.95 to 1.98 frames | 2, 2 |
| Person Key, Keep only the person off | 1.95 to 1.97 frames | 2, 2 |
| Person Key, Keep only the person without the zone | 1.95 to 1.97 frames | 2, 2 |
| Person Key, Faster edges | 0.79 frames | 2, 2 |
| Depth Key, defaults | 3.1 to 4.0 frames | 3 to 4, 3 to 4 |

Ranges are over three separate runs, each figure the lower and higher of the right and left moves; Depth Key varies with how busy the Neural Engine is. The test renders once per tick of OBS's video thread, as OBS does; an earlier version paced itself on its own clock, drifted against the video frame time, and measured 2 or 3 frames at random. Render thread time per frame stayed under 14 ms (median about 1 ms) in these runs, including while Depth Blur's person option loaded and dropped the person model every second.

Containment (`tools/depth-e2e/run.sh ... person contain`, a `tools/person-seg/make_contain_seq.py` sequence: you hold still while a smaller copy of your head and shoulders, then a tall patch of your own skin and shirt texture, slides in from the side until it touches you, holds, and slides away; `tools/person-seg/contain-measure.py`). Matte on the distractor while it is away from you, and on you:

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
- **Depth Blur** offers the same option with Keep the person sharp: the person outline and the picture line up exactly, and the depth shown is the newest made no later than that frame (it trails by another frame or so, which only moves the background blur).

Measured through libobs on an Apple M4 (`tools/depth-e2e/run.sh ... person align <sequence>`, then `tools/person-seg/align-measure.py`). The script works out which input frame each output picture is by matching its pixels (every frame has fresh noise, so the match is exact), then how many frames the alpha is off from that frame's true outline:

| Setup | Picture held back | Cutout off its picture while moving |
| --- | --- | --- |
| Person Key, Line up on (3 runs, person sliding at 360 px a second) | 2 frames | 0.00 to 0.02 frames |
| Person Key, Line up off (same runs) | 0 frames | 1.95 to 1.99 frames |
| Person Key, Line up on, hand speed (1080 px a second) | 2 frames | 0.00 frames |
| Person Key, Line up off, hand speed | 0 frames | 2.00 to 2.01 frames |
| Depth Blur with the person, Line up on (4 runs) | 3 frames | not measured (its output has no alpha to compare) |

In each run 1 to 5 of about 236 frames measured a frame more or less of delay, with or without the option (the test's own timing). Render thread time stayed under 7 ms per frame with the option on.

Person Key limits (first pass):

- Something that touches you and sits inside the zone joins you: in the test the lookalike, pressed against your head, is kept while it touches (0.67) and fades out about a second after it moves off. The Safety box can cut such a spot for good.
- The main person is the biggest one Vision finds. A second person who is bigger, or nearer, takes over, and only one person is kept.
- The edge follows the guided filter's 512 x 288 fit: fine hair comes out soft, and a background close to your colour (dark cap against a dark room) can leave a faint rim. A little Shrink / grow hides it.
- Depth is not used to drop things far behind you. The depth model would add its own 3 or more frames of lag and a second model on the Neural Engine, which is the opposite of what the Person Key is for.
- Faster edges makes a fast moving edge see-through for a frame or two, which is why it is off.
- Line up video delays the whole picture, so audio needs the matching Sync Offset by hand. Depth Key does not have the option yet.
- macOS only (Core ML and Vision).

## Depth model: Standard or Stable

Both depth filters can use either model, so you can compare them live on your own camera.

| | Standard | Stable |
| --- | --- | --- |
| Model | Apple's Core ML [Depth Anything V2 Small](https://huggingface.co/apple/coreml-depth-anything-v2-small), Apache-2.0 | [Video Depth Anything Small](https://huggingface.co/depth-anything/Video-Depth-Anything-Small), Apache-2.0, converted locally |
| Runs on | Neural Engine, GPU or Automatic | GPU only |
| Time per depth map, Apple M4 (model alone) | 23 ms on the Neural Engine | 72 ms |
| Frame to frame flicker (model alone, `tools/depth-quality`) | 1.20 | 0.41 (about 3 times steadier) |
| In the bundle | Always (fetched before building) | Only if `tools/fetch-stable-model.sh` was run before building |

Stable is a video model: besides the frame it takes what it saw in up to 31 earlier frames (kept as the first frame of the sequence, an older frame that moves along 41 frames behind, and the newest frames, as the reference streaming code does), so depth holds still where the picture does. It starts a fresh sequence after a pause of 2 seconds without frames. Its edges are as crisp as Standard's and the two agree on the layout of the scene (98% in the quality test).

Why GPU only: on the Neural Engine Stable's first load compiles for about 43 minutes and it then takes 590 ms per depth map. On the GPU it shares the chip OBS draws with, so watch your frame times with it on a busy scene.

The status line at the top of the settings says which model runs, on what, its time per depth map and how far the depth trails the picture, for example "Stable depth model (GPU): 87 ms per depth map, 191 ms behind the picture." If the settings ask for Stable and the build does not have it, Standard runs instead and the status line says so.

Measured through the plugin itself (`tools/depth-e2e/run.sh ... models`, Depth Blur's Depth map view, 90-frame pan, zoom and moving cutout played forward and back at 30 fps, Apple M4 while other work kept the machine busy): frame to frame flicker 0.59 to 0.70% for Standard against 0.20 to 0.21% for Stable, about 3 times steadier, after the plugin's own smoothing. Stable's own time was 77 to 85 ms per depth map when the machine was quiet and 120 to 600 ms when it was not (its GPU is shared). Switching back and forth while the sequence plays kept every frame under 50 ms on the render thread, and the depth never stood still longer than with either model alone.

How far depth trails a moving subject, measured with `tools/depth-e2e/run.sh ... lag` (a cutout that moves at 12 px a frame, then stops, then a cut; Depth Blur's Depth map view, which is the depth Depth Key cuts with; Apple M4; median of three runs, frames at 30 fps):

| | While moving | Settled after a stop | After a cut |
| --- | --- | --- | --- |
| Standard | 4 frames | 11 | 5 |
| Stable | 9 frames | 9 | 6 |

Stable trails by about 5 frames more than Standard because each of its depth maps takes 3 to 4 times as long and shares the GPU with OBS. The model itself barely trails: with smoothing off its lag matches how old its depth is. Before smoothing was set in time and the readback shortened, Stable trailed by 14.5 frames while moving and took 16 to settle; Standard by 6 and 13.

Stable uses more memory: about 80 MB of temporal caches plus up to about 110 MB of frame history, on top of the model.

## Sharing the depth model

Depth filters on the same source join one depth worker per source, Depth model and Run the model on setting. The model runs once per frame; each filter keeps its own smoothing, auto focus or cutoff tracking, and output, worked out from that one result. Only the first filter to draw each video frame reads the frame back for the model; the others reuse its depth. The settings status line says when a model is shared.

The person model is shared the same way: a Person Key and Depth Blur's Keep the person sharp on one source run it once, each with its own subject lock.

Filters on different sources, or with a different Depth model or Run the model on, each get their own model. Two models compete for the Neural Engine: measured on an Apple M4, one model takes 23 to 29 ms per depth map, and two running at once take 42 to 48 ms each.

Cost per frame on an Apple M4, 1376 x 768 still, OpenGL, from `tools/depth-e2e/run.sh ... key` (render thread time inside the filter chain, and frame time with 30 frames drawn back to back, which is mostly GPU time):

| Filters on the source | Render thread | Frame, GPU bound |
| --- | --- | --- |
| None | 0.03 to 0.15 ms | 0.19 to 0.38 ms |
| Depth Blur | 0.14 to 0.30 ms | 0.93 to 1.19 ms |
| Depth Key, defaults (Softness 2 px) | 0.12 to 0.33 ms | 1.27 to 1.47 ms |
| Depth Key, Softness and Shrink / grow 0 | 0.10 to 0.17 ms | 0.69 to 0.89 ms |
| Depth Key then Depth Blur, one shared model | 0.14 to 0.38 ms | 0.98 to 1.20 ms |

Ranges are over six runs. Both filters together measured no slower than Depth Key alone, which these numbers cannot explain; treat the frame column as a rough guide. The model itself runs off the render thread and is not in these numbers.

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
- **Shaders:** `tools/effect-check/check.sh /path/to/obs-studio` builds a harness from the real libobs effect parser and OpenGL shader translator, parses `data/effects/power-blur.effect` exactly as OBS does, then compiles every stage with `glslangValidator`: the GLSL OBS runs on macOS and Linux, and an approximation of the Direct3D 11 HLSL OBS runs on Windows (glslang's HLSL front end, not Microsoft's fxc). Needs `brew install glslang simde`, and a checkout with `libobs`, `libobs-opengl` and `deps/glad`.
- **In OBS:** the blur was tried in OBS 33.0.3 on macOS. The setup outline has not been tried in OBS yet.
- **Depth Blur:** `tools/depth-e2e/run.sh` starts libobs from OBS.app headless (OpenGL, its own config folder), loads the built plugin and OBS's image source, renders Depth Blur on a still image until the model answers, and saves each view as a PNG. Not yet tried in the OBS app.
- **Depth Key:** `tools/depth-e2e/run.sh <plugin> <image> <out> key [sequence]` keys a still (each view, Manual cutoff, Shrink / grow and Edge refine variants), puts it in a scene over a colour layer to check the alpha composites in OBS, times it against Depth Blur and with both on one source, and plays a frame sequence (`tools/depth-quality/make_seq.py`) through it at 30 fps, saving every keyed frame. Not yet tried in the OBS app.
- **Depth lag:** `tools/depth-e2e/run.sh <plugin> <image> <out> lag <sequence>` plays a `tools/depth-quality/make_lag_seq.py` sequence (a cutout that moves, stops, moves back, then a cut to the mirror image) through Depth Blur's Depth map view on each model, with and without smoothing, and prints the plugin's timing log; `tools/depth-e2e/lag-measure.py <sequence> <out>` turns it into lag while moving, settling after a stop, and the step response to the cut. Not yet tried in the OBS app.
- **Depth model choice:** `tools/depth-e2e/run.sh <plugin> <image> <out> models <sequence>` plays a moving sequence through Depth Blur's Depth map view on Standard, on Stable, while switching between them, and with the filter off as a control, then times a still on each model; `tools/depth-e2e/model-compare.py <sequence> <out>` turns that into flicker, lag after each switch and render thread times, and the test prints each model load and switch with the frame it happened on. `E2E_MODEL=stable` runs the Depth Blur and Depth Key tests on Stable. Not yet tried in the OBS app.
- **Person Key:** `tools/depth-e2e/run.sh <plugin> <image> <out> person still` keys a still with each view and with the lock off, Faster edges, Edge refine off and a safety box, and renders Depth Blur with and without Keep the person sharp. `... person lag <sequence>` plays a `tools/person-seg/make_person_seq.py` sequence through the Person Key (lock on, off, regions only, Faster edges) and Depth Key, keeps every matte, prints render thread times, and switches Depth Blur's person option on and off every second while playing; `tools/person-seg/measure.py <sequence> <out>/<setup> ...` gives lag, cut recovery and flicker. `... person align <sequence>` plays it through the Result view with and without Line up video, and Depth Blur lined up, keeping colour and alpha; `tools/person-seg/align-measure.py <sequence> <out>/<setup> ...` gives the picture delay and how far the cutout is off its picture. `... person contain <sequence>` plays a `tools/person-seg/make_contain_seq.py` sequence with the lock off and on; `tools/person-seg/contain-measure.py <sequence> <out>/<setup> ... --sheet sheet.png` scores leakage and coverage and saves a contact sheet. Not yet tried in the OBS app.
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
data/effects/power-window.inc    power window shape, shared by Power Blur and the Person Key's safety box
data/effects/depth.effect        Depth Blur, Depth Key and Person Key shaders (prep, blur radius, gather, matte, key, guided filter)
src/depth-blur-filter.c   Depth Blur: settings, render passes
src/depth-key-filter.c    Depth Key: settings, render passes
src/person-key-filter.c   Person Key: settings, render passes
src/person-matte.c/.h     colour guided filter from the small person matte to full resolution
src/frame-delay.c/.h      holds the picture back to line it up with its matte
src/subject-lock.c/.h     keeps the person matte on the main person: zone and connected regions
src/person-track.m/.h     Apple Vision person tracker with a plain C interface
src/power-window.c/.h     power window settings, properties and shader parameters
src/depth-input.c/.h      render thread side of depth: readback ring, depth upload
src/depth-share.c/.h      one depth worker per source, shared by depth filters; model choice
src/depth-worker.c/.h     runs the model on its own thread
src/depth-post.c/.h       range normalizing, smoothing over time, auto focus
src/depth-model.m/.h      Core ML wrapper with a plain C interface (depth and the recurrent person matte)
models/                   the models, from tools/fetch-depth-model.sh, fetch-stable-model.sh and fetch-person-model.sh (not in git)
data/locale/en-US.ini     all interface text
tools/effect-check/       shader check without OBS
tools/depth-bench/        depth model latency on this Mac
tools/depth-e2e/          headless Depth Blur, Depth Key and Person Key tests through libobs, model comparison
tools/subject-lock-test/  subject lock unit test (no libobs)
tools/person-seg/         person cutout bench, model export, lag and containment sequences and scoring
tools/depth-quality/      depth model flicker and edge checks, model conversion
preview/                  interface preview (separate work)
```

## License

GPL-3.0-or-later. See `COPYING`.

The Person Key runs RobustVideoMatting, which is GPL-3.0, so the whole plugin is GPL-3.0-or-later. Parts of `src/scene-items.c` follow `libobs/obs-scene.c` (GPL-2.0-or-later, which allows GPL-3.0). The models are not part of this repository: each fetch script downloads the original weights from their authors and converts them on your Mac.

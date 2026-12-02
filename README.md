# Power Blur for OBS Studio

One video filter, **Power Blur** (`power_blur_filter`), that blurs a source, a whole scene, or only the layers beneath a chosen layer, through a DaVinci Resolve style power window.

- **Blur type:** Gaussian or Directional (motion style, with an angle).
- **Blur amount:** 0 to 100 px. Stays fast at large amounts (see [Performance](#performance)).
- **Power window:** rectangle (with corner roundness) or circle/ellipse, with center, size, rotation, inner and outer feather, and Invert. Off blurs the whole frame. Inverted blurs outside the shape, which gives a blur vignette.
- **Setup outline:** shows the window edge, its feather rings and its center while you adjust it, and stays off the live picture.

On macOS there are two more filters driven by a depth model: **Depth Blur** (`depth_blur_filter`), fake depth of field, see [Depth Blur](#depth-blur-macos), and **Depth Key** (`depth_key_filter`), background removal without a green screen, see [Depth Key](#depth-key-macos).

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
| While adjusting (default) | For 2 seconds after the last change to any window setting, then it fades out over about half a second. Just opening the settings does not show it. Hidden while OBS is live, see below. |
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

How it works:

- The model runs on its own thread at up to 30 depth maps a second, on a 518 x 392 copy of the frame. The render thread reads that copy back one frame after it asked for it, so it does not wait for the GPU or the model. Depth trails the picture by about 100 ms with Standard and 200 to 300 ms with Stable; the status line shows the measured figure.
- Depth Blur and Depth Key on the same source share one model (when Depth model and Run the model on match), so it runs once per frame. See [Sharing the depth model](#sharing-the-depth-model).
- Depth is relative, so each depth map is stretched between its 2nd and 98th percentile, and those move slowly. Focus percentages are of that range, not of metres.
- The depth map is upsampled with the full resolution picture as a guide (joint bilateral), so depth edges follow outlines instead of the model's coarse grid.
- The blur gathers a disc of each pixel's own radius at half resolution (or smaller for big blurs). A sharp subject never smears into the blurred background behind it.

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
- **Not yet checked:** the Windows build.

## Layout

```
CMakeLists.txt            build, packaging (.plugin bundle on macOS)
cmake/obsconfig.h.in      stand-in for the header an OBS build generates
src/plugin-main.c         module entry, registers the filter
src/power-blur-filter.c   the filter: settings, properties, render passes
src/scene-items.c/.h      Layers below: draws scene items like libobs does
src/live-state.c/.h       knows when OBS is streaming, recording or similar
data/effects/power-blur.effect   shaders (down, up, Gaussian, directional, composite, outline)
data/effects/depth.effect        Depth Blur and Depth Key shaders (prep, blur radius, gather, matte, key)
src/depth-blur-filter.c   Depth Blur: settings, render passes
src/depth-key-filter.c    Depth Key: settings, render passes
src/depth-input.c/.h      render thread side of depth: readback ring, depth upload
src/depth-share.c/.h      one depth worker per source, shared by depth filters; model choice
src/depth-worker.c/.h     runs the model on its own thread
src/depth-post.c/.h       range normalizing, smoothing over time, auto focus
src/depth-model.m/.h      Core ML wrapper with a plain C interface
models/                   the depth models, from tools/fetch-depth-model.sh and tools/fetch-stable-model.sh (not in git)
data/locale/en-US.ini     all interface text
tools/effect-check/       shader check without OBS
tools/depth-bench/        depth model latency on this Mac
tools/depth-e2e/          headless Depth Blur and Depth Key tests through libobs, model comparison
tools/depth-quality/      depth model flicker and edge checks, model conversion
preview/                  interface preview (separate work)
```

## License

GPL-3.0-or-later. See `COPYING`.

The Person Key runs RobustVideoMatting, which is GPL-3.0, so the whole plugin is GPL-3.0-or-later. Parts of `src/scene-items.c` follow `libobs/obs-scene.c` (GPL-2.0-or-later, which allows GPL-3.0). The models are not part of this repository: each fetch script downloads the original weights from their authors and converts them on your Mac.

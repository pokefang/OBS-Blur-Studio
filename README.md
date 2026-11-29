# Power Blur for OBS Studio

One video filter, **Power Blur** (`power_blur_filter`), that blurs a source, a whole scene, or only the layers beneath a chosen layer, through a DaVinci Resolve style power window.

- **Blur type:** Gaussian or Directional (motion style, with an angle).
- **Blur amount:** 0 to 100 px. Stays fast at large amounts (see [Performance](#performance)).
- **Power window:** rectangle (with corner roundness) or circle/ellipse, with center, size, rotation, inner and outer feather, and Invert. Off blurs the whole frame. Inverted blurs outside the shape, which gives a blur vignette.
- **Setup outline:** shows the window edge, its feather rings and its center while you adjust it, and stays off the live picture.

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
| While adjusting (default) | While this filter's settings are open (the Filters window or its properties), and for 2 seconds after the last change to any window setting or after the settings close, then it fades out over about half a second. Hidden while OBS is live, see below. |
| Always | All the time, including on stream and in recordings. A warning says so when you pick it. |
| Off | Never. Use it to judge the final look with the settings open. |

**Live means** streaming, recording (also while paused), replay buffer or virtual camera is running. While live, While adjusting hides the outline on any source that is in Program. A source that is only in the Studio Mode preview, or not in Program at all, still shows it, so you can set up the next shot while live. The settings show a note when you open them live.

Line width follows the size of the filtered frame (one unit per 540 px of its shorter side), so it looks the same wherever the frame is shown fitted to a view, such as the Filters window or a full canvas preview. A filter cannot know how large a view draws it, so a small source in a large canvas shows thinner lines.

Older settings with **Show mask overlay** checked open as Outline: Always, unchecked as While adjusting.

## Performance

- **Gaussian:** the image is halved up to five times until the remaining blur is about 3 px, blurred with a separable Gaussian there, then scaled back up with a tent filter. Cost stays roughly flat from 10 px to 100 px: at most 5 down passes, 2 blur passes and 5 up passes, most of them on small textures. The small extra blur the down and up passes add is subtracted from the Gaussian so the total stays close to the setting.
- **Directional:** two passes of 16 taps at full resolution. The first pass uses a fine step and the second a step 16 times larger, which together give an even 256 position line for 32 texture reads per pixel.
- Blurring happens in linear light on premultiplied alpha, so transparent edges do not darken.

## Known limits

All of these apply to **Layers below** only, because of the manual item rendering described above. This layer and All layers use the normal filter path and have none of them.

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
data/locale/en-US.ini     all interface text
tools/effect-check/       shader check without OBS
preview/                  interface preview (separate work)
```

## License

GPL-2.0-or-later, the same as OBS Studio. Parts of `src/scene-items.c` follow `libobs/obs-scene.c`. See `COPYING`.

# Power Blur

Blurs a source, a whole scene, or only the layers beneath a chosen layer, through a DaVinci Resolve style power window. Filter id `power_blur_filter`. It has no macOS only code, but only the macOS build has been checked so far.

## Settings, in order

Within what OBS's filter settings allow (no tabs or columns), the most used settings come first, settings that do not apply are hidden, and the rest sit under **Show advanced settings**, a tick box that is off by default. Ticking it only shows or hides those settings: they keep working, with their values, either way. Hover a setting for a longer explanation.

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

## How each Blur target works

| Target | Put the filter on | What gets blurred |
| --- | --- | --- |
| This layer | Any source, scene or group | The source the filter is on, including filters above Power Blur in its list. On a scene this is the whole scene, the same as All layers. |
| All layers | A scene or group | The whole composite of the scene. |
| Layers below | A scene or group | Every layer beneath the chosen **Layer**. The chosen layer and everything above it are drawn sharp on top. |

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

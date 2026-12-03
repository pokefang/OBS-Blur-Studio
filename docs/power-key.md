# Power Key (macOS)

Removes the background around a person without a green screen, with a person matting model, [RobustVideoMatting](https://github.com/PeterL1n/RobustVideoMatting) MobileNetV3 (GPL-3.0). It knows what a person is, so it does not keep the desk or the wall you lean on, and it follows you about 2 frames (67 ms at 30 fps) behind the picture. The output is premultiplied with real alpha. Needs the person model from `tools/fetch-person-model.sh` (see the [README](../README.md#fetch-the-person-model)).

It was called Person Key. Its filter id `person_key_filter` and its setting keys are unchanged, so scenes saved with earlier versions keep it with their settings. A filter you added before keeps the name it was given in the Filters list until you rename it.

## Settings, in order

Within what OBS's filter settings allow (no tabs or columns), the most used settings come first, settings that do not apply are hidden, and the rest sit under **Show advanced settings**, a tick box that is off by default. Ticking it only shows or hides those settings: they keep working, with their values, either way. Hover a setting for a longer explanation.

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

## What each setting does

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

## How it works

- The model runs on its own thread on a 512 x 288 copy of the frame, read back one frame later, so the render thread never waits for it: 3 to 5 ms per matte on the Neural Engine of an M4 (wherever Core ML picks on a Mac without one). It runs on every video frame, with no rate limit (at 60 fps that is 60 mattes a second, still under a third of the Neural Engine's time at 3 to 5 ms each); a cap at 30 a second would show every other frame's matte a frame late at 60 fps, so there is none. It is recurrent (it remembers the last frames), and starts a new sequence on a scene cut (a big change in a small thumbnail between frames) or after a 2 second pause.
- The matte is refined to full resolution with a colour guided filter (He, Sun and Tang, the fast version): fit at 512 x 288 on the small frame, applied to the full picture, in sRGB encoded colour. A colour guide, not grey, keeps a dark cap apart from a dark room.
- Keep only the person runs on the small matte on the model's thread (`src/subject-lock.c`), about 1 ms:
  - The person tracker (Vision upper body boxes, faces and body pose, about 8 ms, on its own thread beside the model) finds the main person: the biggest, and the same one as before when it is still there. Around them it draws a soft zone over head, shoulders, torso and arms, widening below the shoulders and open to the bottom of the frame, and the matte fades out away from it. The tracker runs a frame or two behind the matte, so the zone leaves room for that. When nobody is found (turned away, covered) the zone holds for half a second, then relaxes to the whole frame over 1.5 seconds.
  - The matte is split into connected regions. A region stays when it holds the person's face, chest or a pose joint, or for about a second when it was kept before and sits in the zone (a hand the pose missed). Without the tracker the biggest region stays. Islands go. Kept regions keep a few pixels around them, so their soft edges stay.
  - No popping: matte that was already there and is newly kept (something touching you) fades in over a few frames, and a region that is dropped fades out as a whole over a few frames, even while it moves. Matte that is new this frame (your own edge moving) is kept at once, so the lock adds no lag: measured 1.95 to 1.98 frames behind with it and without it.
- Shrink / grow and Softness blur the matte with a box blur and cut the resulting ramp at a level, so the edge moves and feathers by exact pixel amounts.
- Power Keys on the same source share one model, so it runs once per frame, each with its own subject lock. Only the first to draw each video frame reads the frame back for the model. The status line says when the model is shared.

## Measurements

Measured on an Apple M4, OpenGL, through libobs (`tools/headless-test/run.sh ... lag`, a 1280 x 720 sequence of a person sliding left and right at 360 px a second, then a cut to the mirror image; `tools/person-model/measure.py`):

| Setup | Behind while moving | Frames to recover from a cut (50%, 90%) |
| --- | --- | --- |
| Power Key, defaults | 1.95 to 1.98 frames | 2, 2 |
| Power Key, Keep only the person off | 1.95 to 1.97 frames | 2, 2 |
| Power Key, Keep only the person without the zone | 1.95 to 1.98 frames | 2 to 3, 2 to 3 |
| Power Key, Faster edges | 0.79 to 0.85 frames | 2, 2 |

Ranges are over separate runs, each figure the lower and higher of the right and left moves. The test renders once per tick of OBS's video thread, as OBS does; an earlier version paced itself on its own clock, drifted against the video frame time, and measured 2 or 3 frames at random. Render thread time per frame was about 1 ms (median), with occasional worst frames of 7 to 23 ms across runs, under the 50 ms limit.

Containment (`tools/headless-test/run.sh ... contain`, a `tools/person-model/make_contain_seq.py` sequence: you hold still while a smaller copy of your head and shoulders, then a tall patch of your own skin and shirt texture, slides in from the side until it touches you, holds, and slides away; `tools/person-model/contain-measure.py`). Matte on the distractor while it is away from you, and on you:

| Setup | Lookalike, away | Patch, away | You (1 is whole) |
| --- | --- | --- | --- |
| Keep only the person off | 0.85 | 0.09 | 1.00 |
| Keep only the person, no zone | 0.03 | 0.00 | 1.00 |
| Defaults | 0.03 | 0.00 | 1.00 |

## Line up video with the cutout

The cutout always trails the picture a little: the model needs the frame first. Normally the filter shows the newest picture with the newest cutout, made about 2 frames earlier, so a fast hand pokes out of its cutout at the leading edge and leaves a gap behind. With **Line up video with the cutout** the filter keeps the last few frames, shows the frame the newest cutout was made from, and fits the cutout's edge on that same frame. Picture and cutout then match exactly, and the whole video runs a fixed few frames late.

- **Set your audio to match.** The status line under the option shows the delay, for example "Video held back 67 ms (2 frames)". In OBS open Edit > Advanced Audio Properties and set your mic's Sync Offset to that number, so your voice stays in sync with your lips. The delay does not change while you stream.
- **Automatic** starts at 2 frames, watches how old the cutout is when it is shown for a second (after a second to warm up), and settles on the age it reaches nearly every frame. From then on it stays fixed, and only steps up one frame (once, logged) if cutouts keep arriving too late for the held back frame. Frames the model skips while busy do not count; those frames show the cutout made just before. Pick 1 to 5 frames to set it yourself.
- **Never stale:** after a pause in rendering, a scene cut, a model switch or a change of size, only frames from the last few frame times are shown, never an old one, and the delay builds back up over a few frames. A picture whose cutout is not there yet shows with the newest one made before it.
- **Memory:** the held frames live on the GPU, 7 full frames of the source at its own format: about 58 MB at 1920 x 1080 (8 bit), 232 MB at 3840 x 2160, twice that for 16 bit (HDR) sources. Plus 8 small cutouts with their small frames, about 7 MB.

Measured through libobs on an Apple M4 (`tools/headless-test/run.sh ... align <sequence>`, then `tools/person-model/align-measure.py`). The script works out which input frame each output picture is by matching its pixels (every frame has fresh noise, so the match is exact), then how many frames the alpha is off from that frame's true outline:

| Setup | Picture held back | Cutout off its picture while moving |
| --- | --- | --- |
| Power Key, Line up on (3 runs, person sliding at 360 px a second) | 2 frames | 0.00 to 0.02 frames |
| Power Key, Line up off (same runs) | 0 frames | 1.95 to 1.99 frames |
| Power Key, Line up on, hand speed (1080 px a second) | 2 frames | 0.00 frames |
| Power Key, Line up off, hand speed | 0 frames | 2.00 to 2.01 frames |

In each run 1 to 5 of about 236 frames measured a frame more or less of delay, with or without the option (the test's own timing). Render thread time stayed under 10 ms per frame with the option on.

## Limits

- Something that touches you and sits inside the zone joins you: in the test the lookalike, pressed against your head, is kept while it touches (0.67) and fades out about a second after it moves off. The Safety box can cut such a spot for good.
- The main person is the biggest one Vision finds. A second person who is bigger, or nearer, takes over, and only one person is kept.
- The edge follows the guided filter's 512 x 288 fit: fine hair comes out soft, and a background close to your colour (dark cap against a dark room) can leave a faint rim. A little Shrink / grow hides it.
- Depth is not used to drop things far behind you. A depth model would add its own 3 or more frames of lag and a second model on the Neural Engine, which is the opposite of what the Power Key is for.
- Faster edges makes a fast moving edge see-through for a frame or two, which is why it is off.
- Line up video delays the whole picture, so audio needs the matching Sync Offset by hand.
- macOS only (Core ML and Vision).

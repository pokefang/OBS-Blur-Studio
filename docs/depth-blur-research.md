# Depth-driven blur: research notes (2026-11-28)

## Recommendation
Prototype with **Depth Anything V2 Small** as Apple's Core ML fp16 model, called from a small Objective-C++ file in this plugin.

- Run inference on a worker thread at about 256 to 518 px and about 15 fps.
- Read frames back through a `gs_stagesurface` ring so OBS never waits on the GPU.
- Upload depth as a texture, smooth it over time and upsample it edge-aware on the GPU.
- Drive a new variable-radius blur pass from it: focus distance, focus range, falloff.

## Verified facts
- **Apple Core ML model:** [apple/coreml-depth-anything-v2-small](https://huggingface.co/apple/coreml-depth-anything-v2-small).
  - License apache-2.0. 24.8M parameters.
  - fp16 package 49.8 MB. fp32 package 99.2 MB.
  - Latency (small-float16, Neural Engine): M1 Max 32.80 ms, M3 Max 24.58 ms.
  - The model input size is not stated. Evaluation images were stretched to 518x396.
- **Model licenses:** [Depth-Anything-V2 README](https://github.com/DepthAnything/Depth-Anything-V2): "Small model is under the Apache-2.0 license. Base/Large/Giant models are under the CC-BY-NC-4.0 license." Use Small only for anything we might sell.

## Unverified leads
- **Depth Anything 3 Small:** reportedly Apache-2.0. A community Core ML conversion exists, with no latency figure.
- **Video Depth Anything Small:** Apache-2.0, and likely less flicker. Its speed is unknown, so test it second.
- **Apple Depth Pro:** too slow for live use, and not under an open-source license. Skip it.
- **obs-backgroundremoval:** v1.1.0 added a depth-based focal blur, and the current tree may have dropped it. It is GPL-3.0, so read it for ideas but don't copy code.
- **Existing plugins:** no dedicated OBS depth-of-field plugin built on Depth Anything was found.

## Blur technique (from general knowledge)
- Convert depth to a signed circle of confusion: focus distance, a focus range as a dead zone, and a falloff curve.
- Blur with a gather disc (Vogel or golden-angle, 16 to 32 taps at half resolution).
  - Weight each tap by `min(tap_CoC, centre_CoC)`, or reject taps that are in front of the centre and sharper, so sharp edges don't bleed.
- Cheap first version: pick between the existing pre-blurred levels per pixel by circle of confusion.
- Flicker: smooth over time, and normalize each frame's depth range with a slowly moving percentile min and max.

## Open questions
1. Answered 2026-11-28 on an Apple M4: the model's input is fixed at 518x392, so other sizes need a re-export. Neural Engine 23.0 ms, GPU 43.9 ms, all units 23.7 ms, CPU 53.4 ms (`tools/depth-bench/run.sh`). Effect on OBS GPU load in the app is still open.
2. Answered 2026-12-01 on an Apple M4 (`tools/depth-quality/`, 90-frame moving sequence). Keep Apple's DA V2 Small 518x392 (23.8 ms Neural Engine, flicker 1.20). Video Depth Anything Small is now offered beside it as "Stable" (GPU only, converted locally by `tools/fetch-stable-model.sh`), so it can be compared live.
   - Video Depth Anything Small: about 3x less flicker (0.41), but 72 ms on the GPU, and the Neural Engine load is unusable (43 min first load, then 590 ms).
   - DA3 Small (community Core ML): 48 ms, softer edges, and a different depth layout. Worse on every measure.
   - DA V2 Small re-exported at 364x280: 10.8 ms, 1.6x more flicker, softer edges. A possible "Fast" option.
   - DA V2 Small at 252x196: 3.7 ms but unreliable layout. Not shippable.
3. Windows path: ONNX Runtime with DirectML, same Small weights. Check the ONNX mirror's license.
4. The plugin was GPL-2.0 when this was written; it is now GPL-3.0-or-later (RobustVideoMatting, used by Person Key, is GPL-3.0).

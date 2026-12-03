# Realtime keying: research notes (2026-11-28)

## Verdict
CorridorKey 2.0 is not viable as a live OBS filter, and its license rules out a paid plugin.

## CorridorKey 2.0 (verified)
- **Repo:** [nikopueringer/CorridorKey2.0](https://github.com/nikopueringer/CorridorKey2.0), public. It processes video files offline: `infer.py` reads a clip and writes alpha and foreground.
- **Hardware:** the README requires an NVIDIA RTX 30-series or newer GPU with 4 GB of VRAM or more, plus CUDA PyTorch. Weights are about 5 GB. There is no Mac path and no fps figures.
- **License:** CC BY-NC-SA 4.0, with extra terms that take precedence over it:
  - no repackaging as a standalone product or as part of a competing product
  - no charging for it
  - no paid inference API
  - derivatives must be free
  - commercial integration needs a written agreement with Corridor Digital
- **Model (unverified detail):** reportedly two stages built on frozen C-RADIOv4, MoGe-2 and RVM small.

## CorridorKey v1 (from the researcher, unverified)
- **Model:** about 300 MB. Needs green or blue screen footage plus a coarse alpha hint on every frame.
- **Mac support:** README mentions MPS and MLX. No fps numbers.
- **License:** the same non-commercial share-alike terms.
- **Existing plugin:** an OFX plugin for Resolve and Nuke exists ([CorridorKey-Runtime](https://github.com/alexandremendoncaalvaro/CorridorKey-Runtime)). There is no OBS plugin.

## Better path
1. **GPU shader chroma keyer**, matching this plugin's style: YCbCr distance, spill suppression, edge feather. About 1 to 2 weeks, and no license risk.
2. **Optional ML edge refinement afterwards:** RobustVideoMatting (no trimap needed) is the usual starting point. Check its license and Core ML status. MatAnyone has a non-commercial license.

## Open questions
- Free or paid plugin? This decides every license path.
- Licenses of RobustVideoMatting and MODNet.

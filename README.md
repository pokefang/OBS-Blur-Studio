# OBS Fang Effects

Video filters for [OBS Studio](https://obsproject.com) by Design Buff LLC.

- **Power Blur** blurs a source, a whole scene, or only the layers beneath a chosen layer, inside or outside a soft power window (rectangle or ellipse, like DaVinci Resolve's). See [docs/power-blur.md](docs/power-blur.md).
- **Power Key** (macOS) removes the background around a person without a green screen, with a person matting model that runs on the Neural Engine about 2 frames behind the picture. See [docs/power-key.md](docs/power-key.md).

Status: prelaunch. Built and tested on macOS (Apple silicon) with OBS 33.0.3. Release builds are not signed or notarized yet.

OBS Fang Effects is an independent plugin. It is not affiliated with or endorsed by the OBS Project.

## Install on macOS

There is no release download yet, so [build it from source](#build-from-source-on-macos) first.

1. Quit OBS.
2. Copy `obs-fang-effects.plugin` into `~/Library/Application Support/obs-studio/plugins/` (create the `plugins` folder if it is missing).
3. Open OBS. Right-click a source or scene, choose **Filters**, click **+** under Effect Filters and pick **Power Blur** or **Power Key**.

If macOS blocks the plugin because it is not notarized, allow it in **System Settings > Privacy & Security**, or remove the quarantine flag:

```sh
xattr -dr com.apple.quarantine ~/Library/Application\ Support/obs-studio/plugins/obs-fang-effects.plugin
```

Scenes saved with earlier versions (the plugin was called Power Blur, and Power Key was called Person Key) keep their filters and settings: the filter ids and setting keys have not changed. Remove the old `obs-power-blur.plugin` from the plugins folder, or OBS loads two plugins that register the same filters.

## Build from source on macOS

You need the Xcode command line tools, CMake and SIMDe, and the libobs headers from an obs-studio checkout that matches your OBS version (here 33.0.3):

```sh
brew install cmake simde
git clone --depth 1 --branch 33.0.3 --filter=blob:none --sparse https://github.com/obsproject/obs-studio.git ~/src/obs-studio
git -C ~/src/obs-studio sparse-checkout set libobs frontend/api

git clone https://github.com/pokefang/OBS-Fang-Effects.git
cd OBS-Fang-Effects
cmake -S . -B build -DOBS_SOURCE_DIR=$HOME/src/obs-studio
cmake --build build
```

The bundle lands in `build/obs-fang-effects.plugin`. With OBS at `/Applications/OBS.app` it links against `libobs.framework` and `obs-frontend-api.dylib` inside the app (change that with `-DOBS_APP_PATH=...`); without it, libobs symbols are resolved when OBS loads the plugin.

With an OBS development install (obs-deps, a Linux `libobs-dev` package, or an OBS build tree on `CMAKE_PREFIX_PATH`), CMake finds libobs itself and `OBS_SOURCE_DIR` is not needed. On Linux the plugin installs to `lib/obs-plugins` and its data to `share/obs/obs-plugins/obs-fang-effects`.

### Fetch the person model

Power Key needs the [RobustVideoMatting](https://github.com/PeterL1n/RobustVideoMatting) MobileNetV3 model (GPL-3.0). It is not in git and nobody hosts a converted copy. This script downloads the official v1.0.0 weights and the pinned source from the authors, checks both by SHA-256, and converts them on your Mac to a 512 x 288 Core ML model in `models/`, in under a minute:

```sh
tools/fetch-person-model.sh
cmake -S . -B build -DOBS_SOURCE_DIR=$HOME/src/obs-studio
cmake --build build
```

CMake looks for the model when it configures, so run it again as above; the build then compiles the model into the bundle. The script needs Python 3.9 to 3.12; its first run makes a virtual environment with torch and coremltools in `models/.venv-stable` (about 1 GB). Set `PY=/path/to/python` to use a Python that already has them (versions in `tools/person-model/requirements.txt`), and `RVM_WEIGHTS=` and `RVM_SRC=` to reuse files you already downloaded. Without the model the build still works (CMake warns), and Power Key passes the picture through and says why.

## Tests

The shader check needs glslang and two more folders of the obs-studio checkout; the headless tests need `/Applications/OBS.app` and a built plugin.

```sh
# Shaders: parses each effect as OBS does and compiles it as GLSL and HLSL
brew install glslang
git -C ~/src/obs-studio sparse-checkout add libobs-opengl deps/glad
tools/effect-check/check.sh ~/src/obs-studio

# Subject lock unit test (no libobs)
tools/subject-lock-test/run.sh

# Headless load test: both filters register, old saved settings load, the settings views
OBS_SOURCE_DIR=~/src/obs-studio tools/headless-test/run.sh build/obs-fang-effects.plugin none test-out load
```

The second argument is an image, which only the `still` test reads. `tools/headless-test/run.sh` also runs `still`, `lag`, `align` and `contain` tests of Power Key on a still or on a test sequence made by `tools/person-model/`. What each covers, and the latest results, are in [docs/testing.md](docs/testing.md) and [docs/power-key.md](docs/power-key.md#measurements).

## Repository layout

```
CMakeLists.txt         build and packaging (.plugin bundle on macOS)
cmake/                 stand-in for the obsconfig.h an OBS build generates
data/effects/          shaders: power-blur.effect, power-key.effect, power-window.inc
data/locale/en-US.ini  all interface text
src/plugin-main.c      module entry, registers the filters
src/power-blur-filter.c, scene-items.*, live-state.*, power-window.*
                       Power Blur: settings, render passes, Layers below, live detection, power window
src/power-key-filter.c, person-matte.*, frame-delay.*, subject-lock.*, person-track.*
                       Power Key: settings, edge refinement, Line up video, subject lock, Vision tracker
src/model-input.*, model-share.*, model-worker.*, matte-model.*
                       the person model: frame readback, sharing per source, worker thread, Core ML
models/                the converted person model (not in git, from tools/fetch-person-model.sh)
tools/                 model fetch script, shader check, headless and unit tests, model bench
docs/                  filter guides, testing, research notes (keying, and the depth blur earlier
                       versions had), an early interface preview
```

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md).

## License and credit

Copyright (C) 2026 Design Buff LLC. Free software under the [GNU General Public License, version 3 or later](COPYING), with two additional terms under its section 7 in [ADDITIONAL-TERMS](ADDITIONAL-TERMS):

- **Credit:** keep the copyright and license notices, and keep this line in the documentation and any About or credits screen of a version you distribute:
  > Based on OBS Fang Effects by Design Buff LLC, https://github.com/pokefang/OBS-Fang-Effects
- **Name:** the names "OBS Fang Effects" and "Fang Effects" are not licensed. A modified version must use a different name.

Power Key runs RobustVideoMatting, which is GPL-3.0, and parts of `src/scene-items.c` follow OBS Studio's `libobs/obs-scene.c` (GPL-2.0-or-later). The model is not in this repository; the fetch script downloads it from its authors. Credits for third-party work are in [NOTICE](NOTICE).

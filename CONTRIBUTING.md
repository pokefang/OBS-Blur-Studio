# Contributing

Thanks for helping. Issues and pull requests are welcome at https://github.com/pokefang/OBS-Fang-Effects.

## Before you open a pull request

1. Build with no warnings: `cmake -S . -B build -DOBS_SOURCE_DIR=$HOME/src/obs-studio && cmake --build build`.
2. Run the checks in the README's [Tests](README.md#tests) section that cover your change, and say in the pull request which ones you ran and what they printed.
3. Keep each commit to one change, with a short message that says what it does.

## Rules worth knowing

- **Saved scenes must keep loading.** Never change a filter id (`power_blur_filter`, `person_key_filter`) or a setting key. The headless `load` test checks that settings saved by earlier versions load unchanged.
- **The render thread never waits** for the model or the tracker. Slow work goes on the model worker's threads.
- **All interface text** lives in `data/locale/en-US.ini`.
- **New source files** start with the same license header as the others.

## License

By contributing you agree that your contribution is licensed under the GNU General Public License, version 3 or later, with the additional terms in ADDITIONAL-TERMS, like the rest of the project.

## Forks

You are welcome to fork. The license asks two things of a fork you distribute: keep the credit line from ADDITIONAL-TERMS, and give it a name other than "OBS Fang Effects" or "Fang Effects".

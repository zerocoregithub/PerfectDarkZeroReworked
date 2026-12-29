# Reworked on PerfectDarkZeroRecomp 3.0

This directory contains the modified game and SDK files for the 3.0 base. Earlier v13 directories describe the older release. Keep both halves of this overlay together. See [PerfectDarkZeroRecomp 3.0](https://github.com/nikolaygorb/PerfectDarkZeroRecomp/tree/3.0) and its [pinned ReXGlue fork](https://github.com/nikolaygorb/rexglue-sdk/tree/1b149f17543898d47ed6ccde1ad7b6ce35ac72b4).

## Build on Windows

Use a fresh destination outside this repository. Run from this directory with Python 3.10+, CMake, Clang, Ninja and glslangValidator available. Preserve source line endings in this overlay. The script checks the game and SDK revisions, the working trees and inventory before copying files.

    git clone --branch 3.0 --recursive https://github.com/nikolaygorb/PerfectDarkZeroRecomp.git ../../pdzr-build
    python apply.py ../../pdzr-build
    cd ../../pdzr-build
    python tools/build-pdz-output.py glslangValidator

Supply your legally owned supported game files in the new checkout's assets folder with default.xex directly inside. Do not commit the checkout, generated guest code, configs, game data or caches.

    cmake --preset win-amd64-release
    cmake --build out/build/win-amd64-release --target perfectdarkzerorecomp perfectdarkzerorecomp_launcher

Keep the runtime and both GPU plugins matched to the game. With the same toolchain, configure as above and build the rexruntime, rexgpu-native and rexgpu-xenos targets to rebuild the libraries. Keep the SDK submodules, build definitions, FFmpeg overlay and libmspack sources at the pinned versions. Preserve upstream licences. The new button icon metadata comes from upstream settings/button_icons.toml. The program uses a built-in number display if the optional local font is absent.

# Building from source (Windows)

You need your own copy of the game. Its program is translated to C++ on your PC while building;
neither it nor the translation is in this repository.

## Tools
Visual Studio 2022 Build Tools (with CMake and Ninja), LLVM/clang, Git and Python 3.

## 1. ReXGlue SDK v0.15.0, with our changes
Clone https://github.com/rexglue/rexglue-sdk with its submodules, check out tag `v0.15.0`, run
`git apply <this repository>/patches/rexglue-sdk-v0.15.0.patch`, then build and install it as its
own instructions say. The changes are listed in `docs/sdk_changes.md`.

## 2. Other people's files
Each folder's `SOURCE.txt` says which release to take them from.

| Put | From |
|---|---|
| `thirdparty/NVIDIA-DLSS/lib/nvsdk_ngx_d.lib`, `bin/nvngx_dlss.dll` | https://github.com/NVIDIA/DLSS |
| `thirdparty/FidelityFX-SDK/bin/amd_fidelityfx_dx12.dll` | FidelityFX SDK v1.1.4 |
| `thirdparty/DXC/bin/dxcompiler.dll` | DirectXShaderCompiler v1.10.2611 |

## 3. The game
Put the game's unpacked files in `assets/`, with its program as `assets/default.xex` (the setup
launcher unpacks them into `data/assets`).

## 4. Build
    cmake --preset win-amd64 -DCMAKE_PREFIX_PATH=<SDK install folder> -DREXSDK_SOURCE_DIR=<SDK folder>
    cmake --build out/build/win-amd64 --config RelWithDebInfo

The setup launcher is built on its own:

    cmake -S setup_app -B out/setup -G Ninja -DCMAKE_BUILD_TYPE=Release -DREXSDK_DIR=<SDK folder>
    cmake --build out/setup

These steps were written from the build files and have not been tried on a second computer.

# Credits

This Motocross Madness (XBLA) PC port is a free, open-source fan project. It
stands on the work of these people and projects. Keep this list up to date.
The port's own code is under the MIT license (`LICENSE`); other work keeps its own license.

## Recompilation
- **ReXGlue SDK** (rexglue/rexglue-sdk), BSD-3-Clause: static
  recompiler and runtime. https://github.com/rexglue/rexglue-sdk
- **FFmpeg**, LGPL 2.1 or later: XMA audio decoding, inside the ReXGlue runtime
  (`rexkernel.dll`), built from https://github.com/wmarti/FFmpeg at commit 0604b464c7.
  https://ffmpeg.org
- **Libraries inside the ReXGlue runtime:** excrypt, toml++, xxHash, spdlog (with {fmt}), SIMDe,
  TLSF, Dear ImGui, SDL 3, stb_image, glslang, Vulkan headers, Vulkan Memory Allocator, the
  RenderDoc API header, AMD's DXBC checksum and FidelityFX shaders, and FXAA 3.11 (Timothy
  Lottes, NVIDIA).
- **DirectX Shader Compiler** (Microsoft): `dxcompiler.dll`, which compiles the game's shaders
  (LLVM license, `thirdparty/DXC`). https://github.com/microsoft/DirectXShaderCompiler
- **Xenia** (Ben Vanik and contributors), BSD: the emulator research that
  ReXGlue's runtime and GPU code come from. https://github.com/xenia-project/xenia
  The native renderer's vertex fetch decoding (format numbers, bit layouts,
  signed/normalized rules) and texture untiling follow Xenia's documentation
  of the Xenos GPU.

## Avatars
- **Nacho-recomp** (Otakinho-Radiscal): Doritos Crash Course ReXGlue port.
  It was the first to get working Xbox 360 avatars in a recomp. Our avatar
  code (`src/avatar/`) is its BSD-licensed avatar module, adapted for this
  game. https://github.com/Otakinho-Radiscal/Nacho-recomp
- **Kixenia** (Xenia fork), BSD: the original reimplementation of XAM's avatar
  asset building that Nacho-recomp adapted. See `src/avatar/LICENSE.kixenia`.
- **libmspack** (Stuart Caie), LGPL-2.1: LZX decompression (`lzxd.c`).
  https://www.cabextract.org.uk/libmspack/

## Native renderer
- **Skate 3 Recomp** (mchughalex) and its ReXGlue fork (Tom Clay),
  BSD-3-Clause: the native render interface (`native_rhi`, Direct3D 12
  backend) and the native output hook, ported into our SDK. See
  `docs/sdk_changes.md`. https://github.com/mchughalex/skate3recomp
- **XenosRecomp** (hedge-dev and contributors), MIT: Xbox 360 shader to HLSL
  recompiler, used offline by `tools/xenos_recomp` to convert the game's
  shaders. Source in `thirdparty/XenosRecomp` (license included).
  https://github.com/hedge-dev/XenosRecomp
- **FidelityFX Super Resolution 1** (AMD), MIT: upscaling and sharpening of the
  3D picture. Source in `thirdparty/FidelityFX-FSR`.
  https://github.com/GPUOpen-Effects/FidelityFX-FSR
- **FidelityFX SDK, FSR 3.1** (AMD), MIT: upscaling from several pictures. Headers and
  AMD's signed DLL in `thirdparty/FidelityFX-SDK` (license included).
  https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK
- **DLSS** (NVIDIA), NVIDIA RTX SDKs License: upscaling choice on RTX cards.
  This software contains source code provided by NVIDIA Corporation. The DLSS DLL is not
  shipped; license in `thirdparty/NVIDIA-DLSS`. https://github.com/NVIDIA/DLSS
- **HBAO+** (NVIDIA), Nvidia Source Code License (1-Way Commercial): the HBAO+
  ambient occlusion choice, adapted in `src/native/hbao_plus.hlsl`. Originals and
  license in `thirdparty/HBAOPlus`. https://github.com/NVIDIAGameWorks/HBAOPlus
- SSAO, the lighter choice, is our own code, using the published idea of sampling a
  spiral of depth points around each pixel (Morgan McGuire and others, Scalable
  Ambient Obscurance, 2012).
- **{fmt}** (Victor Zverovich and contributors), MIT: used by the XenosRecomp
  tool. Headers in `thirdparty/fmt` (license included).

## Art
- **Free Input Prompts Pack** (Julio Cacko), CC0 1.0: button icons for keyboard,
  mouse and other controllers, chosen for the planned input support (not in the
  game yet). https://juliocacko.gumroad.com/l/free-input-pack

## Reference and ideas (no code copied)
- **Unleashed Recompiled** (hedge-dev): native renderer design reference.
  https://github.com/hedge-dev/UnleashedRecomp
- **Tekken 6 XEX Recomp** (PotatoRecomp): settings menu and feature list
  ideas. https://github.com/PotatoRecomp/Tekken6-XEXRecomp
- **re:Blue** (Blue Dragon ReXGlue port), BSD-3: settings design (aspect ratio
  and frame-rate options).
- **Percentage-Closer Soft Shadows** (Randima Fernando, NVIDIA, 2005) and
  **interleaved gradient noise** (Jorge Jimenez, 2014): published techniques
  behind the PCSS and Soft shadow filters.
- **ProjectRecomp**, BSD-3: frame-rate and title-update notes.
- **TGP482**: XboxXBERecomp / Xbox 360 recomp work; inspiration for the
  in-game "Recomp Settings" menu.

## The game
Motocross Madness © Microsoft Studios / Hello There Games. This project ships
no game files. You must supply your own copy of the game and the Xbox 360
system update files for avatars.

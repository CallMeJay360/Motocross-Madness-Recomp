# Changes to the ReXGlue SDK (v0.15.0)

This project builds against a locally modified ReXGlue SDK
(`rexglue-sdk`). Every change is listed here so it can be
re-applied to a newer SDK or offered upstream.

## Native renderer support

Ported from the Skate 3 Recomp ReXGlue fork (BSD-3-Clause, Copyright (c) 2026
Tom Clay), reduced to the game-independent parts.

| File | Change |
|------|--------|
| `include/rex/gpu/native_rhi.h` | New. Backend-neutral render interface (buffers, textures, shaders, pipelines, commands). |
| `include/rex/gpu/native_output.h` | New. Hook that lets the game draw the presented frame itself, plus a post-processor over the emulated frame. |
| `src/base/native_output.cpp` | New. The hook registry. In rexbase because the game does not link the runtime-loaded GPU library. |
| `src/gpu/xenos/d3d12/native_rhi_d3d12.{h,cpp}` | New. Direct3D 12 implementation of the render interface. |
| `src/gpu/xenos/d3d12/command_processor.{h,cpp}` | Swap calls the native renderer (falls back to emulated when it declines) and the post-processor; owns and frees the RHI device. |
| `src/gpu/xenos/CMakeLists.txt` | Builds `native_rhi_d3d12.cpp`, links `d3dcompiler`. |
| `src/gpu/xenos/host/d3d12/d3d12_presenter.cpp` | Guest output texture also allows render-target use, so the native renderer can draw into it. |
| `src/base/CMakeLists.txt` | Builds `native_output.cpp`. |

### Render interface extensions for the native 3D pass (2026-12-22)

| File | Change |
|------|--------|
| `include/rex/gpu/native_rhi.h` | Precompiled shader bytecode in `ShaderDesc`; register spaces for bindings and static samplers; texture tables up to 20, static samplers up to 16; mirror address mode; vertex formats R32_UINT, R16G16_FLOAT, R8G8B8A8_SNORM, B8G8R8A8_UNORM; `SetIndexBuffer32`. |
| `src/gpu/xenos/d3d12/native_rhi_d3d12.cpp` | Implements the above; static samplers visible to all stages; the shader-resource state covers vertex shaders too (vertex texture fetch). |

Not yet done: the Vulkan implementation (needed for Linux / Steam Deck
native).

### Frames between guest swaps (2026-12-23)

| File | Change |
|------|--------|
| `include/rex/gpu/native_output.h`, `src/base/native_output.cpp` | `SetNativeFrameTimer`: the game says when it wants to show a frame between two swaps; `NativeOutputContext::between_swaps`. `SetNativeSwapTimer`: how long a swap that came early waits, so frames follow each other evenly. |
| `src/gpu/xenos/command_processor.{h,cpp}` | `IssueNativeFrame` (does nothing by default), called when a frame is due while the GPU thread waits for commands, or in a `WAIT_REG_MEM` packet. |
| `src/gpu/xenos/d3d12/command_processor.{h,cpp}` | `IssueNativeFrame` for Direct3D 12, also called before a draw when a frame is due; keeps the last swap's output sizes for it. |

The present thread (`src/gpu/present_thread.cpp`) sleeps in `WaitForFrame` until
a swap. `NotifyImageBetweenSwaps` in `src/gpu/xenos/xenos_graphics_driver_base`
wakes it for the frames between, without counting them as the game's frames.

`TakePresentedFrames` (same header, counted in
`src/gpu/xenos/host/presenter.cpp`) tells how many new images reached the window
and how far apart.

### Libraries that record commands themselves (2026-12-23, for FSR 3.1)

| File | Change |
|------|--------|
| `include/rex/gpu/native_rhi.h`, `src/gpu/xenos/d3d12/native_rhi_d3d12.cpp` | `Cmd::RecordNative`, `Device::NativeDevice`, `Device::NativeResource`, `Device::AtShutdown`; `kTextureUsageUnorderedAccess`, `ResourceState::kUnorderedAccess`. |
| `src/gpu/xenos/d3d12/deferred_command_list.{h,cpp}` | `CallWithCommandList`: a function called with the real command list when execution gets to it. |

## Earlier fixes

| File | Change |
|------|--------|
| `src/gpu/xenos/draw_state.{h,cpp}`, `pipeline/texture/cache.cpp` | Raw 16-bit integer resolve copies (terrain textures built on the GPU). |
| `src/gpu/xenos/d3d12/render_target_cache.cpp` | Temporary resolve diagnostics log (remove when no longer needed). |

## Emulated GPU memory access for the native renderer (2026-12-22)

- `nrhi::Device::GuestGpuMemory()`: a non-owning buffer for the emulated
  GPU's shared memory (byte offset = physical address), bound with
  `Cmd::SetBufferSrv`.
- `nrhi::Cmd::PrepareGuestGpuMemoryRead()`: transitions the shared memory for
  shader reads (uses `D3D12SharedMemory::UseForReading`, keeping its state
  tracking correct).
- `D3D12CommandProcessor::GetSharedMemory()` accessor.
- Depth stencil view slots raised from 8 to 64, with the same failure (changing
  the resolution while playing ran out and crashed the driver).
- Render target view slots raised from 64 to 1024; `CreateTexture` now fails
  cleanly when they run out (it used to return a texture with no view, which
  crashed in OMSetRenderTargets).

## Native RHI: more blend factors and ops

include/rex/gpu/native_rhi.h, src/gpu/xenos/d3d12/native_rhi_d3d12.cpp:
- BlendFactor adds kSrcColor, kInvSrcColor, kDstColor, kInvDstColor,
  kDstAlpha, kInvDstAlpha, kSrcAlphaSaturate (appended; existing values keep
  their numbers).
- BlendOp adds kSubtract, kRevSubtract, kMax.
- The D3D12 backend maps them to the matching D3D12_BLEND / D3D12_BLEND_OP.
Needed by the 3D pass, which replays the game's own blend state.

## Native resolve callback

include/rex/gpu/native_output.h, src/base/native_output.cpp:
- NativeResolveContext and SetNativeResolveHandler / HasNativeResolveHandler
  / InvokeNativeResolveHandler: a game callback that runs on the GPU thread
  right after the emulated GPU executes a resolve, in command order, with the
  written physical range and a native Cmd.

src/gpu/xenos/d3d12/command_processor.{h,cpp}:
- IssueCopy (both the normal and the readback path) goes through
  ResolveAndNotifyNative, which runs the resolve, then the handler.
- InvalidateStateAfterNativePass: after the handler, forgets the cached
  pipeline, root signature, descriptor heaps, viewport/scissor, topology and
  render targets, as at the start of a submission.

src/gpu/xenos/d3d12/native_rhi_d3d12.{h,cpp}:
- NativeRhiBeginPass: returns the Cmd for a mid-frame pass (no frame
  maintenance, unlike NativeRhiBeginFrame).

Why: a native pass recorded at the swap may see memory the guest already
rewrote for the next frame; at the resolve, guest GPU memory holds exactly
what the commands so far produced.

## Compare functions

include/rex/gpu/native_rhi.h, src/gpu/xenos/d3d12/native_rhi_d3d12.cpp:
CompareFunc adds kNever and kNotEqual, so every Xenos depth function maps.

## Rectangle geometry shaders

include/rex/gpu/native_rhi.h, src/gpu/xenos/d3d12/native_rhi_d3d12.cpp:
ShaderStage::kGeometry and GraphicsPipelineDesc::gs (optional, between vs
and ps). Why: Xenos rectangle lists have no D3D12 equivalent.

## Stencil

include/rex/gpu/native_rhi.h, src/gpu/xenos/d3d12/native_rhi_d3d12.cpp:
- Format::kD32_FLOAT_S8 (typeless resource, D32_FLOAT_S8X24_UINT views,
  shader views read R32_FLOAT_X8X24).
- StencilOp, StencilFaceDesc and stencil fields in DepthStateDesc.
- Cmd::SetStencilRef and Cmd::ClearStencil.
Why: the game's SMAA passes mark and test edges with stencil.

## Draw observer

include/rex/gpu/native_output.h, src/base/native_output.cpp,
src/gpu/xenos/d3d12/command_processor.cpp: SetNativeDrawObserver; the D3D12
command processor calls it at each draw (before execution) with the
primitive, count, fetch constants, RB_STENCILREFMASK(_BF) and
PA_SU_SC_MODE_CNTL (culling).

NativeResolveContext::copy_dest_info carries RB_COPY_DEST_INFO (the red/blue
swap bit). NativeOutputContext carries the gamma ramp (table, PWL, which is
active): the presenter applies it before the post processor, so a native
image drawn there must apply it itself.

The draw observer also passes PA_SU_VTX_CNTL (pixel center convention),
RB_COLORCONTROL and RB_ALPHA_REF (alpha test, alpha to coverage) and
RB_SURFACE_INFO (MSAA mode), the float constants, and the active vertex
shader's microcode and hash (Direct3D patches vertex shaders per vertex
declaration, so the guest object's copy isn't always what runs).

GraphicsPipelineDesc::front_counter_clockwise picks the front-face winding
(the Xenos face bit).
Why: the game's D3D keeps the stencil reference where the game-side capture
can't find it; the GPU registers are authoritative.

## GPU debugging aids (gpu.d3d12)

- `NativeDrawContext::rb_color_mask` (RB_COLOR_MASK) is passed per draw.
- `NativeDrawContext::rb_blendcontrol0` (RB_BLENDCONTROL0) is passed per draw.
- New setting `gpu.d3d12.dred` (d3d12_settings.h): records DRED
  breadcrumbs and page faults without the debug layer (previously only
  with `gpu.d3d12.debug`); d3d12_provider.cpp enables it for either.
- With the debug layer, an ID3D12InfoQueue1 message callback logs the first
  200 errors and warnings (they otherwise reach only an attached debugger).
Why: a GPU hang left no trace in the log; these named the faulting state.

## Window-sized output

include/rex/gpu/native_output.h, src/base/native_output.cpp,
src/gpu/xenos/host/presenter.{h,cpp}, src/gpu/xenos/d3d12/command_processor.cpp:
SetNativeOutputWindowSized makes the output image as large as it is shown in
the window. The emulated image keeps its size (NativeOutputContext::emulated_*)
in the top left corner, and the post processor fills the rest.
Why: the output was 1280x720, so native 3D at a higher resolution, and the HUD,
were shrunk to that and enlarged again.

## Output aspect ratio from the game

`SetNativeOutputAspect(width, height)` sets the shape the image is shown at,
from the next frame on, in place of `gpu.xenos.present_aspect`.
`NativeOutputContext::window_width/height` give the window's size, for an
aspect ratio that follows it. D3D12 only.

Static samplers can also read a fixed border color outside the texture
(`AddressMode::kBorderBlack`, `kBorderWhite`).

Sampler tables (`BindingParamKind::kSamplerTable`, `Device::CreateSamplerTable`,
`Cmd::SetSamplerTable`): samplers that can change without new pipelines. The
native passes now bind a sampler heap of their own next to their texture heap.

Pipelines may have no pixel shader (`GraphicsPipelineDesc::ps` null), for draws
that only write depth.

GPU timing: `Cmd::ProfileRegion(name)` marks where a part of the native renderer's work
starts, and `Device::TakeProfile` gives the time each part took. Only with the SDK's own
`perf.gpu_timing` setting on; otherwise it does nothing.
`Cmd::StartPicture`/`EndPicture` and `Device::TakePictureTimes` time whole pictures, always.

Skipping emulated draws: `SetNativeTargetFilter` (native_output.h) lets the game say which
render targets it draws natively, by RB_SURFACE_INFO. Draws into those are skipped unless
they write memory (their vertex buffers are still loaded, as native reads them), and
resolves from them only report their destination.

`Cmd::SetShadingSize(pixels)`: 2x2 or 4x4 pixels share one run of the pixel shader in the draws
that follow (D3D12 variable rate shading; `D3D12Provider::GetCoarsestShading` tells what the GPU
can). GPUs without 4x4 use 2x2.

`Cmd::SetRenderTargetLevel(texture, mip)` draws into one level of a texture; render target
textures get a view per level.

The draw observer also gets the first 32 boolean constants of both shader stages.

Textures that are only copied to and sampled share 32 MB heaps (`TextureMemory`), as creating
each with memory of its own took 0.2 ms.

The video memory line in the log comes every 18000 pictures instead of 600: asking takes 3 ms.

`kShaderVisibleViews` is 262144 instead of 32768. When it was full, draws were left out.

`Cmd::StartPixelCount`/`EndPixelCount` count the pixels that pass the depth test in the draws between
them, and `Device::LastPixelCount` gives the newest finished count without waiting (D3D12 occlusion
queries). For games that draw something only if it can be seen.

The draw observer also gets the polygon offset, and `GraphicsPipelineDesc` takes a depth bias.

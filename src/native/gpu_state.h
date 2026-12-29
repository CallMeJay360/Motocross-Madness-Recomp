// Native renderer: Xbox 360 GPU state registers to native pipeline state.
// Shared by the 3D scene pass and the 2D pass.

#pragma once

#include <cstdint>

#include <rex/gpu/native_rhi.h>

namespace moto::native {

// RB_DEPTHCONTROL: bit 0 stencil on, 1 depth test, 2 depth write, 4-6
// depth function, 7 separate back-face stencil, 8-19 front stencil
// (function, fail, pass, depth-fail ops: 3 bits each), 20-31 back stencil.
inline constexpr uint32_t kDepthBits = 0x76;
inline constexpr uint32_t kStencilEnable = 0x1;
inline constexpr uint32_t kStencilBits = 0xFFFFFF81;

// RB_STENCILREFMASK: reference in bits 0-7, read mask 8-15, write mask 16-23.
inline constexpr uint32_t kStencilMaskBits = 0xFFFF00;

// blend_control: RB_BLENDCONTROL. color_mask: written channels, RGBA bits.
rex::gpu::nrhi::BlendStateDesc BlendFor(uint32_t blend_control, bool blend_enable,
                                        uint32_t color_mask);

rex::gpu::nrhi::DepthStateDesc DepthFor(uint32_t depth_control, uint32_t stencil_ref_mask);

}  // namespace moto::native

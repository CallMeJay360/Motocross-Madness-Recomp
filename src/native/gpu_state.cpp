// Native renderer: Xbox 360 GPU state to native state. See gpu_state.h.

#include "native/gpu_state.h"

namespace moto::native {
namespace {

namespace nrhi = rex::gpu::nrhi;

constexpr uint32_t kStencilBackFace = 0x80;

// Xenos blend factor (RB_BLENDCONTROL field) to native. The constant-color
// factors (12-15) have no native blend constant yet and fall back to one.
// An alpha factor can't name a color, so colors map to their alpha.
nrhi::BlendFactor ToBlendFactor(uint32_t xbox, bool for_alpha) {
  switch (xbox) {
    case 0: return nrhi::BlendFactor::kZero;
    case 4: return for_alpha ? nrhi::BlendFactor::kSrcAlpha : nrhi::BlendFactor::kSrcColor;
    case 5: return for_alpha ? nrhi::BlendFactor::kInvSrcAlpha : nrhi::BlendFactor::kInvSrcColor;
    case 6: return nrhi::BlendFactor::kSrcAlpha;
    case 7: return nrhi::BlendFactor::kInvSrcAlpha;
    case 8: return for_alpha ? nrhi::BlendFactor::kDstAlpha : nrhi::BlendFactor::kDstColor;
    case 9: return for_alpha ? nrhi::BlendFactor::kInvDstAlpha : nrhi::BlendFactor::kInvDstColor;
    case 10: return nrhi::BlendFactor::kDstAlpha;
    case 11: return nrhi::BlendFactor::kInvDstAlpha;
    case 16: return for_alpha ? nrhi::BlendFactor::kOne : nrhi::BlendFactor::kSrcAlphaSaturate;
    default: return nrhi::BlendFactor::kOne;
  }
}

nrhi::BlendOp ToBlendOp(uint32_t xbox) {
  switch (xbox) {
    case 1: return nrhi::BlendOp::kSubtract;
    case 2: return nrhi::BlendOp::kMin;
    case 3: return nrhi::BlendOp::kMax;
    case 4: return nrhi::BlendOp::kRevSubtract;
    default: return nrhi::BlendOp::kAdd;
  }
}

}  // namespace

nrhi::BlendStateDesc BlendFor(uint32_t blend_control, bool blend_enable, uint32_t color_mask) {
  nrhi::BlendStateDesc blend;
  blend.write_mask = uint8_t(color_mask);
  if (!blend_enable) return blend;
  const uint32_t c = blend_control;
  blend.enable = true;
  blend.src = ToBlendFactor(c & 0x1F, false);
  blend.op = ToBlendOp((c >> 5) & 0x7);
  blend.dst = ToBlendFactor((c >> 8) & 0x1F, false);
  blend.src_alpha = ToBlendFactor((c >> 16) & 0x1F, true);
  blend.op_alpha = ToBlendOp((c >> 21) & 0x7);
  blend.dst_alpha = ToBlendFactor((c >> 24) & 0x1F, true);
  return blend;
}

nrhi::DepthStateDesc DepthFor(uint32_t depth_control, uint32_t stencil_ref_mask) {
  // Xenos function order: never, less, equal, less-equal, greater,
  // not-equal, greater-equal, always. Stencil ops share nrhi's order.
  static constexpr nrhi::CompareFunc kFuncs[8] = {
      nrhi::CompareFunc::kNever,    nrhi::CompareFunc::kLess,
      nrhi::CompareFunc::kEqual,    nrhi::CompareFunc::kLessEqual,
      nrhi::CompareFunc::kGreater,  nrhi::CompareFunc::kNotEqual,
      nrhi::CompareFunc::kGreaterEqual, nrhi::CompareFunc::kAlways};
  nrhi::DepthStateDesc depth;
  depth.test_enable = (depth_control & 0x2) != 0;
  depth.write_enable = depth.test_enable && (depth_control & 0x4) != 0;
  depth.func = kFuncs[(depth_control >> 4) & 7];
  depth.stencil_enable = (depth_control & kStencilEnable) != 0;
  if (depth.stencil_enable) {
    auto face = [](uint32_t bits) {
      nrhi::StencilFaceDesc f;
      f.func = kFuncs[bits & 7];
      f.fail = nrhi::StencilOp((bits >> 3) & 7);
      f.pass = nrhi::StencilOp((bits >> 6) & 7);
      f.depth_fail = nrhi::StencilOp((bits >> 9) & 7);
      return f;
    };
    depth.front = face(depth_control >> 8);
    depth.back = (depth_control & kStencilBackFace) ? face(depth_control >> 20) : depth.front;
    // One read and write mask in D3D12: the front face's (back-face
    // stenciling with different masks hasn't been seen).
    depth.stencil_read_mask = uint8_t(stencil_ref_mask >> 8);
    depth.stencil_write_mask = uint8_t(stencil_ref_mask >> 16);
  }
  return depth;
}

}  // namespace moto::native

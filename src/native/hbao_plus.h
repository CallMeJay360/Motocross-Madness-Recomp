// Native renderer: NVIDIA HBAO+ ambient occlusion (hbao_plus.hlsl, adapted from
// thirdparty/HBAOPlus).
//
// Works from every pixel of the scene, where SSAO uses a quarter of them: finer
// on small details and steadier in motion, but slower.

#pragma once

#include <cstdint>

#include <rex/gpu/native_rhi.h>

#include "native/ambient_occlusion.h"
#include "native/fullscreen_pass.h"

namespace moto::native {

class HbaoPlusPass {
 public:
  bool Init(rex::gpu::nrhi::Device& device);

  // As SsaoPass::Draw.
  void Draw(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd, const OcclusionScene& scene,
            float intensity);

  // As SsaoPass::Result, but before the blur's second direction, which draws
  // straight onto the scene.
  rex::gpu::nrhi::Texture* Result() const { return blurred_.texture; }

 private:
  FullscreenPass pass_;
  rex::gpu::nrhi::Pipeline* linearize_ = nullptr;
  rex::gpu::nrhi::Pipeline* normals_from_depth_ = nullptr;
  rex::gpu::nrhi::Pipeline* deinterleave_ = nullptr;
  rex::gpu::nrhi::Pipeline* occlude_ = nullptr;
  rex::gpu::nrhi::Pipeline* reinterleave_ = nullptr;
  rex::gpu::nrhi::Pipeline* blur_ = nullptr;
  rex::gpu::nrhi::Pipeline* blur_and_apply_ = nullptr;
  rex::gpu::nrhi::Pipeline* upsample_and_apply_ = nullptr;  // high resolutions
  rex::gpu::nrhi::Format apply_format_ = rex::gpu::nrhi::Format::kUnknown;
  EffectImage meters_;
  EffectImage normals_;
  EffectImage meters_tiles_;
  EffectImage occlusion_tiles_;
  EffectImage occlusion_;
  EffectImage blurred_;
};

}  // namespace moto::native

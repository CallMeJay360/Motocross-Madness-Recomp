// Native renderer: sharpening, with the last step of AMD FSR1 (RCAS,
// thirdparty/FidelityFX-FSR).
//
// Runs on the finished 3D picture at the screen's size, so it goes with every kind of
// anti-aliasing and upscaling. It holds back where a pixel already stands out from
// its neighbours, so edges get no bright or dark outlines. The HUD is drawn later.

#pragma once

#include <cstdint>
#include <string>

#include <rex/gpu/native_rhi.h>

#include "native/fullscreen_pass.h"

namespace moto::native {

class SharpenPass {
 public:
  bool Init(rex::gpu::nrhi::Device& device);

  // Sharpens source (gamma-encoded color, 0 to 1). strength: 0 to 1. Returns the
  // result, readable by pixel shaders until the next call, or nullptr if it can't
  // be drawn.
  rex::gpu::nrhi::TextureView* Sharpen(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd,
                                       rex::gpu::nrhi::TextureView* source, uint32_t width,
                                       uint32_t height, float strength);

 private:
  std::string hlsl_;
  FullscreenPass pass_;
  rex::gpu::nrhi::Pipeline* pipeline_ = nullptr;
  EffectImage image_;
};

}  // namespace moto::native

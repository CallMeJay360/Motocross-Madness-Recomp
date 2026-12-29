// Native renderer: AMD FidelityFX Super Resolution 1 (thirdparty/FidelityFX-FSR).
//
// Enlarges the finished 3D picture to the screen's size, keeping edges crisp
// where a plain stretch blurs them (EASU). FSR1's second step, sharpening, is a
// setting of its own (sharpen_pass.h). Works on one frame at a time, so it needs no
// motion data. The HUD is drawn later, at the screen's own resolution.

#pragma once

#include <cstdint>
#include <string>

#include <rex/gpu/native_rhi.h>

#include "native/fullscreen_pass.h"

namespace moto::native {

class Fsr1Pass {
 public:
  bool Init(rex::gpu::nrhi::Device& device);

  // Draws source (gamma-encoded color, 0 to 1) enlarged to width x height. Returns
  // the result, readable by pixel shaders until the next call, or nullptr if it
  // can't be drawn.
  rex::gpu::nrhi::TextureView* Upscale(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd,
                                       rex::gpu::nrhi::TextureView* source, uint32_t source_width,
                                       uint32_t source_height, uint32_t width, uint32_t height);

 private:
  std::string hlsl_;
  FullscreenPass pass_;
  rex::gpu::nrhi::Pipeline* pipeline_ = nullptr;
  EffectImage image_;
};

}  // namespace moto::native

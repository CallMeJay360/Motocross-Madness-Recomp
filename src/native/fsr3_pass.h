// Native renderer: AMD FSR 3.1 upscaling (thirdparty/FidelityFX-SDK).
//
// Enlarges the 3D picture to the screen's size out of several pictures, each drawn
// shifted by a part of a pixel, so it finds back detail that a single small picture
// doesn't have. It smooths edges as well, so it takes the place of anti-aliasing.
// Works on every graphics card. Runs before sharpening and the HUD.
//
// AMD's code is in amd_fidelityfx_dx12.dll, next to the game. Without it, or on
// another graphics API than Direct3D 12, this isn't available.

#pragma once

#include <chrono>
#include <cstdint>
#include <vector>

#include <rex/gpu/native_rhi.h>

#include "native/fullscreen_pass.h"
#include "native/temporal_upscale.h"

namespace moto::native {

class Fsr3Pass {
 public:
  bool Init(rex::gpu::nrhi::Device& device);

  // Returns the enlarged picture, readable by pixel shaders until the next call, or
  // nullptr. Unbinds the render target.
  rex::gpu::nrhi::TextureView* Upscale(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd,
                                       const TemporalUpscaleInput& input);

  // The next picture has nothing to do with the last one.
  void Forget() { reset_ = true; }

 private:
  // AMD's state for one pair of sizes; it holds the earlier pictures.
  struct Context {
    void* handle = nullptr;
    uint32_t width = 0, height = 0, output_width = 0, output_height = 0;
  };
  struct OldContext {
    void* handle;
    uint64_t submission;  // the last that may use it
  };
  bool UpdateContext(rex::gpu::nrhi::Device& device, const TemporalUpscaleInput& input);
  void DestroyOldContexts(rex::gpu::nrhi::Device& device);

  bool ready_ = false;
  EffectImage output_;
  Context context_;
  std::vector<OldContext> old_contexts_;
  bool failed_ = false;  // for the context's sizes
  bool reset_ = true;
  std::chrono::steady_clock::time_point last_time_;
};

}  // namespace moto::native

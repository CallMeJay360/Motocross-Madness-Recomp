// Native renderer: NVIDIA DLSS upscaling (thirdparty/NVIDIA-DLSS).
//
// Like FSR 3 (fsr3_pass.h) it makes the screen's picture out of several shifted ones,
// but with a neural network, on NVIDIA RTX cards only. It takes the place of
// anti-aliasing; at the screen's own resolution that is what NVIDIA calls DLAA.
//
// NVIDIA's code is in nvngx_dlss.dll, next to the game. Without it, on another card or
// on another graphics API than Direct3D 12, this isn't available.

#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

#include <rex/gpu/native_rhi.h>

#include "native/fullscreen_pass.h"
#include "native/temporal_upscale.h"

namespace moto::native {

class DlssPass {
 public:
  bool Init(rex::gpu::nrhi::Device& device);

  // Returns the enlarged picture, readable by pixel shaders until the next call, or
  // nullptr. Unbinds the render target.
  rex::gpu::nrhi::TextureView* Upscale(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd,
                                       const TemporalUpscaleInput& input);

  // The next picture has nothing to do with the last one.
  void Forget() { reset_ = true; }

  // NVIDIA's state for one pair of sizes; it holds the earlier pictures.
  struct Feature;

 private:
  struct OldFeature {
    std::shared_ptr<Feature> feature;
    uint64_t submission;  // the last that may use it
  };

  // Before the graphics device goes; NVIDIA's code would use it afterwards.
  void Shutdown(void* native_device);

  bool ready_ = false;
  std::shared_ptr<Feature> feature_;
  std::vector<OldFeature> old_features_;
  EffectImage output_;
  bool reset_ = true;
  std::chrono::steady_clock::time_point last_time_;
};

}  // namespace moto::native

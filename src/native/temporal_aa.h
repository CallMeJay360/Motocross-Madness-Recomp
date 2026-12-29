// Native renderer: temporal anti-aliasing (TAA).
//
// Every picture is drawn shifted by a different part of a pixel, and blended into
// what the pictures before it left. Over a few pictures each pixel so gathers
// several points of the scene, which smooths edges and calms thin things that
// would shimmer: fences, spokes, wires. Motion vectors (motion_vectors.h) tell where
// a surface was before; where the old picture doesn't fit, it is held to the colors
// around the pixel, so nothing leaves a trail.
//
// Runs on the finished picture, before upscaling and the HUD.

#pragma once

#include <cstdint>

#include <rex/gpu/native_rhi.h>

#include "native/fullscreen_pass.h"

namespace moto::native {

class TemporalAaPass {
 public:
  // How far a picture's 3D objects are shifted, in pixels, right and down.
  struct Shift {
    float x = 0.0f;
    float y = 0.0f;
  };

  bool Init(rex::gpu::nrhi::Device& device);

  // The shift for the next picture; goes round this many evenly spread points.
  static constexpr uint32_t kShifts = 8;
  Shift NextShift(uint32_t shifts = kShifts);

  // Blends the picture into the earlier ones. motion: MotionPass's image. Returns
  // the result, readable by pixel shaders until the call after the next, or
  // nullptr. Unbinds the render target.
  rex::gpu::nrhi::TextureView* Blend(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd,
                                     rex::gpu::nrhi::TextureView* picture,
                                     rex::gpu::nrhi::TextureView* motion, uint32_t width,
                                     uint32_t height, const Shift& shift);

  // The next picture has nothing to do with the last one.
  void Forget() { has_history_ = false; }

 private:
  FullscreenPass pass_;
  rex::gpu::nrhi::Pipeline* blend_ = nullptr;
  EffectImage images_[2];  // the last result and the one before, in turns
  uint32_t latest_ = 0;
  uint32_t next_shift_ = 0;
  bool has_history_ = false;
};

}  // namespace moto::native

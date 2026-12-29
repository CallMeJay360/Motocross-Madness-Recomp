// Native renderer: what upscalers that gather several pictures (FSR 3, DLSS) need to
// know about the one being enlarged.

#pragma once

#include <cstdint>

#include <rex/gpu/native_rhi.h>

#include "native/fullscreen_pass.h"
#include "native/temporal_aa.h"

namespace moto::native {

// How the depth of the world was drawn.
struct WorldDepth {
  float min = 1.0f;  // of the viewport; the game's go from 1 (near) to 0 (far)
  float max = 0.0f;
  float near_plane = 0.1f;  // meters
  float far_plane = 1000.0f;
  float vertical_view = 1.0f;  // radians, top to bottom
};

// All pictures are in the pixel-shader-resource state.
struct TemporalUpscaleInput {
  rex::gpu::nrhi::TextureView* color = nullptr;   // finished, 0 to 1, stored as red, green, blue
  rex::gpu::nrhi::TextureView* motion = nullptr;  // MotionPass's image
  rex::gpu::nrhi::TextureView* depth = nullptr;   // UpscaleDepthPass's image
  uint32_t width = 0;                             // of all three
  uint32_t height = 0;
  uint32_t output_width = 0;  // at least width and height
  uint32_t output_height = 0;
  TemporalAaPass::Shift shift;  // that the picture was drawn with
  WorldDepth world;
};

// Upscalers want the depth by itself, from 1 at the near plane to 0 at the far one. It
// is taken out of the motion vectors' image.
class UpscaleDepthPass {
 public:
  bool Init(rex::gpu::nrhi::Device& device);
  // Returns the depth, or nullptr.
  rex::gpu::nrhi::TextureView* Draw(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd,
                                    rex::gpu::nrhi::TextureView* motion, uint32_t width,
                                    uint32_t height, const WorldDepth& world);

 private:
  FullscreenPass pass_;
  rex::gpu::nrhi::Pipeline* pipeline_ = nullptr;
  EffectImage image_;
};

}  // namespace moto::native

// Native renderer: motion vectors.
//
// For every pixel, how far what it shows has moved since the picture before.
// Temporal anti-aliasing and upscalers (TAA, DLSS, FSR 2 and later) need this to
// find a surface again in earlier pictures.
//
// Most of the world stands still, so there the camera's movement and the depth
// tell it: one pass over the whole picture. What moves by itself (riders, bikes,
// trees in the wind) is then drawn over it by its own vertex shader, run
// twice: with its constants of now, and those of the picture before.
//
// Water, glass, dust and other see-through effects have the motion of what is
// behind them.

#pragma once

#include <cstdint>
#include <string>

#include <rex/gpu/native_rhi.h>

#include "native/fullscreen_pass.h"

namespace moto::native {

// Slot of the scene's depth among the textures of the moving objects' draws; no
// vertex shader of the game uses it.
constexpr uint32_t kMotionDepthSlot = 14;

// Makes a translated vertex shader output its place in the picture before as
// well, from a second set of vertex constants (b3) and the bones at
// g_EarlierStreams. False, leaving it untouched, if it isn't laid out as expected.
bool AddEarlierPlace(std::string& hlsl);

// The pixel shader to go with it.
extern const char* const kMovingPixelShader;

class MotionPass {
 public:
  // x, y: from where the pixel's surface is to where it was, in parts of the
  // picture's size (y down). z: 1 if it moved by itself, 0 if only the camera did.
  // w: the stored depth, larger is nearer.
  static constexpr rex::gpu::nrhi::Format kFormat = rex::gpu::nrhi::Format::kR16G16B16A16_FLOAT;

  bool Init(rex::gpu::nrhi::Device& device);

  // Fills the image with the camera's movement. before, now: the 4x4 matrices from
  // the world to the screen, rows for column vectors. min_depth, max_depth: of the
  // viewport the depth was drawn with. depth: readable by pixel shaders. False if
  // it couldn't.
  bool DrawCamera(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd,
                  rex::gpu::nrhi::TextureView* depth, uint32_t width, uint32_t height,
                  const float* before, const float* now, float min_depth, float max_depth);


  // Kept in the pixel-shader-resource state.
  const EffectImage& Image() const { return image_; }

 private:
  FullscreenPass pass_;
  rex::gpu::nrhi::Pipeline* camera_ = nullptr;
  EffectImage image_;
};

}  // namespace moto::native

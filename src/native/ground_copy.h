// Native renderer: the nearby ground's color textures.
//
// The game draws a piece of ground with everything lying on it into one picture, makes
// smaller levels of it and compresses each to DXT1. Native keeps the picture itself, with
// smaller levels of its own.

#pragma once

#include <cstdint>

#include <rex/gpu/native_rhi.h>

#include "native/fullscreen_pass.h"

namespace moto::native {

class GroundCopyPass {
 public:
  static constexpr uint32_t kLevels = 5;  // 512 to 32 pixels, as many as the game reads
  static constexpr rex::gpu::nrhi::Format kFormat = rex::gpu::nrhi::Format::kR8G8B8A8_UNORM;

  bool Init(rex::gpu::nrhi::Device& device);

  // Fills all levels of to (render target state) from a picture as large as its first.
  void Copy(rex::gpu::nrhi::Cmd& cmd, rex::gpu::nrhi::TextureView* from,
            rex::gpu::nrhi::Texture* to);

 private:
  FullscreenPass pass_;
  rex::gpu::nrhi::Pipeline* pipeline_ = nullptr;
};

}  // namespace moto::native

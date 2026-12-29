// Native renderer: ambient occlusion.
//
// Darkens creases, corners and the ground under objects, where less light from
// the surroundings gets in. The game has none; this works it out from the
// scene's depth and multiplies the picture by it. Two kinds: SSAO, our own at
// half the 3D resolution, and NVIDIA's HBAO+ at the full resolution
// (hbao_plus.h).

#pragma once

#include <cstdint>

#include <rex/gpu/native_rhi.h>

#include "native/fullscreen_pass.h"

namespace moto::native {

// The scene to darken: its color (render-target state, any format) and depth
// (depth-write state), of which the top left width x height pixels are used.
struct OcclusionScene {
  rex::gpu::nrhi::Texture* color = nullptr;
  rex::gpu::nrhi::Texture* depth = nullptr;
  rex::gpu::nrhi::TextureView* depth_view = nullptr;
  uint32_t width = 0;
  uint32_t height = 0;
  const float* projection = nullptr;  // the camera's 4x4 matrix, for row vectors
};

// Turns stored depth into meters from the camera: meters = scale / (offset - depth).
struct DepthToMeters {
  float offset;
  float scale;
};
DepthToMeters DepthToMetersFor(const float* projection);

constexpr float kOcclusionRadius = 1.0f;  // meters: how far away things still block light
// Meters: from the first on it fades out, far away the haze covers corners anyway.
constexpr float kOcclusionFadeStart = 80.0f;
constexpr float kOcclusionFadeEnd = 160.0f;
// Limits the radius on screen, as a part of the picture's height. Right in front
// of the camera it would span the screen, which is slow and only adds noise.
constexpr float kOcclusionMostRadius = 0.15f;

class SsaoPass {
 public:
  bool Init(rex::gpu::nrhi::Device& device);

  // Leaves both of the scene's textures in the states they came in; the caller has
  // to bind its own targets and pipeline state again. intensity: 1 is normal.
  void Draw(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd, const OcclusionScene& scene,
            float intensity);

  // The last result, white where nothing is darkened. In the
  // pixel-shader-resource state; nullptr before the first Draw.
  rex::gpu::nrhi::Texture* Result() const { return occlusion_.texture; }

 private:
  FullscreenPass pass_;
  rex::gpu::nrhi::Pipeline* distance_ = nullptr;
  rex::gpu::nrhi::Pipeline* occlude_ = nullptr;
  rex::gpu::nrhi::Pipeline* blur_ = nullptr;
  rex::gpu::nrhi::Pipeline* apply_ = nullptr;
  rex::gpu::nrhi::Format apply_format_ = rex::gpu::nrhi::Format::kUnknown;
  EffectImage distances_;  // meters from the camera
  EffectImage occlusion_;
  EffectImage blurred_;  // between the two blur directions
};

}  // namespace moto::native

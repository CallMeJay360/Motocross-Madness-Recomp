// Native renderer: NVIDIA HBAO+ ambient occlusion. See hbao_plus.h.
//
// Steps:
//   1. Linearize: the scene's depth as meters from the camera.
//   2. Normals: which way each pixel's surface faces, from its neighbours.
//   3. Deinterleave: sorts the pixels into 16 tiles, each a quarter of the size
//      with every 4th pixel. Pixels of a tile all look in the same directions, so
//      the GPU reads memory in order, which is what makes this fast enough.
//   4. Occlude: 8 directions with 4 steps each, on the tiles.
//   5. Reinterleave: the tiles back into one picture.
//   6. Blur across, then down, without mixing surfaces at different distances.
//      The second draws straight onto the scene.

#include "native/hbao_plus.h"

#include <algorithm>

// hbao_plus.hlsl as text, embedded by CMake.
extern const char kHbaoPlusHlsl[];

namespace moto::native {
namespace nrhi = rex::gpu::nrhi;
namespace {

constexpr nrhi::Format kMetersFormat = nrhi::Format::kR32_FLOAT;
constexpr nrhi::Format kNormalFormat = nrhi::Format::kR10G10B10A2_UNORM;
constexpr nrhi::Format kOcclusionFormat = nrhi::Format::kR8_UNORM;

// Matches the shaders' constant buffer.
struct Constants {
  int32_t size[2];
  int32_t quarter_size[2];
  float uv_to_view_a[2];
  float uv_to_view_b[2];
  float linearize_depth_a;
  float linearize_depth_b;
  float radius_to_screen;
  float neg_inv_r2;
  float n_dot_v_bias;
  float ao_amount;
  float pow_exponent;
  float foreground_ao_radius_pixels;
  float view_depth_threshold_neg_inv;
  float view_depth_threshold_sharpness;
  float blur_sharpness;
  int32_t reduction;
  float blur_delta[2];
};

// From this many lines on, occlusion is computed at half the size: it's soft anyway, and
// takes a quarter of the time.
constexpr uint32_t kReducedFromHeight = 1440;

}  // namespace

bool HbaoPlusPass::Init(nrhi::Device& device) {
  if (!pass_.Init(device, "hbao+", kHbaoPlusHlsl, sizeof(Constants))) return false;
  linearize_ = pass_.CreatePipeline(device, "LinearizeMain", kMetersFormat);
  normals_from_depth_ = pass_.CreatePipeline(device, "NormalMain", kNormalFormat);
  deinterleave_ = pass_.CreatePipeline(device, "DeinterleaveMain", kMetersFormat);
  occlude_ = pass_.CreatePipeline(device, "OccludeMain", kOcclusionFormat);
  reinterleave_ = pass_.CreatePipeline(device, "ReinterleaveMain", kOcclusionFormat);
  blur_ = pass_.CreatePipeline(device, "BlurMain", kOcclusionFormat);
  return linearize_ && normals_from_depth_ && deinterleave_ && occlude_ && reinterleave_ && blur_;
}

void HbaoPlusPass::Draw(nrhi::Device& device, nrhi::Cmd& cmd, const OcclusionScene& scene,
                        float intensity) {
  if (!linearize_ || !normals_from_depth_ || !deinterleave_ || !occlude_ || !reinterleave_ ||
      !blur_) {
    return;
  }
  const float* projection = scene.projection;
  if (projection[0] == 0.0f || projection[5] == 0.0f) return;  // no camera seen yet
  if (!blur_and_apply_ || apply_format_ != scene.color->format()) {
    apply_format_ = scene.color->format();
    blur_and_apply_ = pass_.CreateMultiplyPipeline(device, "BlurAndApplyMain", apply_format_);
    upsample_and_apply_ =
        pass_.CreateMultiplyPipeline(device, "UpsampleAndApplyMain", apply_format_);
  }
  const uint32_t reduction = scene.height >= kReducedFromHeight ? 2 : 1;
  const uint32_t width = (scene.width + reduction - 1) / reduction;
  const uint32_t height = (scene.height + reduction - 1) / reduction;
  const uint32_t quarter_width = (width + 3) / 4, quarter_height = (height + 3) / 4;
  const uint32_t tiles_width = quarter_width * 4, tiles_height = quarter_height * 4;
  if (!blur_and_apply_ || !upsample_and_apply_ || !meters_.Resize(device, width, height, kMetersFormat) ||
      !normals_.Resize(device, width, height, kNormalFormat) ||
      !meters_tiles_.Resize(device, tiles_width, tiles_height, kMetersFormat) ||
      !occlusion_tiles_.Resize(device, tiles_width, tiles_height, kOcclusionFormat) ||
      !occlusion_.Resize(device, width, height, kOcclusionFormat) ||
      !blurred_.Resize(device, width, height, kOcclusionFormat)) {
    return;
  }

  Constants constants{};
  constants.size[0] = int32_t(width);
  constants.size[1] = int32_t(height);
  constants.quarter_size[0] = int32_t(quarter_width);
  constants.quarter_size[1] = int32_t(quarter_height);
  constants.uv_to_view_a[0] = 2.0f / projection[0];
  constants.uv_to_view_a[1] = -2.0f / projection[5];
  constants.uv_to_view_b[0] = -1.0f / projection[0];
  constants.uv_to_view_b[1] = 1.0f / projection[5];
  // NVIDIA's form of the same: meters = 1 / (depth * a + b).
  const DepthToMeters to_meters = DepthToMetersFor(projection);
  constants.linearize_depth_a = -1.0f / to_meters.scale;
  constants.linearize_depth_b = to_meters.offset / to_meters.scale;
  constants.radius_to_screen = kOcclusionRadius * projection[5] * float(height) * 0.5f;
  constants.neg_inv_r2 = -1.0f / (kOcclusionRadius * kOcclusionRadius);
  constants.n_dot_v_bias = 0.1f;   // NVIDIA's default: ignores nearly flat neighbours
  constants.ao_amount = intensity;
  constants.pow_exponent = 2.0f;   // NVIDIA's default
  constants.foreground_ao_radius_pixels = kOcclusionMostRadius * float(height);
  constants.view_depth_threshold_neg_inv = -1.0f / kOcclusionFadeEnd;
  constants.view_depth_threshold_sharpness =
      kOcclusionFadeEnd / (kOcclusionFadeEnd - kOcclusionFadeStart);
  constants.blur_sharpness = 16.0f;  // NVIDIA's default, per meter
  constants.reduction = int32_t(reduction);

  cmd.Barrier(scene.depth, nrhi::ResourceState::kDepthWrite,
              nrhi::ResourceState::kPixelShaderResource);
  // Slots a step doesn't read hold the scene's depth.
  nrhi::TextureView* const depth = scene.depth_view;
  pass_.Draw(cmd, meters_, linearize_, {depth, depth, depth}, &constants);
  pass_.Draw(cmd, normals_, normals_from_depth_, {meters_.view, depth, depth}, &constants);
  pass_.Draw(cmd, meters_tiles_, deinterleave_, {meters_.view, depth, depth}, &constants);
  pass_.Draw(cmd, occlusion_tiles_, occlude_, {meters_tiles_.view, normals_.view, depth},
             &constants);
  pass_.Draw(cmd, occlusion_, reinterleave_, {depth, depth, occlusion_tiles_.view}, &constants);
  constants.blur_delta[0] = 1.0f / float(width);
  pass_.Draw(cmd, blurred_, blur_, {meters_.view, depth, occlusion_.view}, &constants);

  constants.blur_delta[0] = 0.0f;
  constants.blur_delta[1] = 1.0f / float(height);
  if (reduction == 1) {
    cmd.SetRenderTargets(scene.color, nullptr);
    pass_.DrawToTarget(cmd, width, height, blur_and_apply_, {meters_.view, depth, blurred_.view},
                       &constants);
  } else {
    pass_.Draw(cmd, occlusion_, blur_, {meters_.view, depth, blurred_.view}, &constants);
    cmd.SetRenderTargets(scene.color, nullptr);
    pass_.DrawToTarget(cmd, scene.width, scene.height, upsample_and_apply_,
                       {meters_.view, depth, occlusion_.view}, &constants);
  }
  cmd.Barrier(scene.depth, nrhi::ResourceState::kPixelShaderResource,
              nrhi::ResourceState::kDepthWrite);
  cmd.FlushBarriers();
}

}  // namespace moto::native

// Native renderer: input of the upscalers that gather several pictures. See
// temporal_upscale.h.

#include "native/temporal_upscale.h"

namespace moto::native {
namespace nrhi = rex::gpu::nrhi;
namespace {

constexpr nrhi::Format kFormat = nrhi::Format::kR32_FLOAT;

constexpr const char* kHlsl = R"(
cbuffer Constants : register(b0) { float g_MinDepth, g_MaxDepth; };
Texture2D g_Motion : register(t0);
void VsMain(uint id : SV_VertexID, out float4 position : SV_Position) {
  float2 uv = float2((id << 1) & 2, id & 2);
  position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}
float DepthMain(float4 position : SV_Position) : SV_Target {
  float stored = g_Motion.Load(int3(position.xy, 0)).w;
  return saturate((stored - g_MaxDepth) / (g_MinDepth - g_MaxDepth));
}
)";

}  // namespace

bool UpscaleDepthPass::Init(nrhi::Device& device) {
  if (!pass_.Init(device, "upscale depth", kHlsl, 2 * sizeof(float))) return false;
  pipeline_ = pass_.CreatePipeline(device, "DepthMain", kFormat);
  return pipeline_ != nullptr;
}

nrhi::TextureView* UpscaleDepthPass::Draw(nrhi::Device& device, nrhi::Cmd& cmd,
                                          nrhi::TextureView* motion, uint32_t width,
                                          uint32_t height, const WorldDepth& world) {
  if (!pipeline_ || !image_.Resize(device, width, height, kFormat)) return nullptr;
  const float range[] = {world.min, world.max};
  pass_.Draw(cmd, image_, pipeline_, {motion, motion, motion}, range);
  return image_.view;
}

}  // namespace moto::native

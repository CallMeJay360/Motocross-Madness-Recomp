// Native renderer: the nearby ground's color textures. See ground_copy.h.

#include "native/ground_copy.h"

namespace moto::native {
namespace nrhi = rex::gpu::nrhi;
namespace {

constexpr const char* kHlsl = R"(
cbuffer Constants : register(b0) { int g_Size; };  // source pixels across one pixel
Texture2D<float4> g_Source : register(t0);

void VsMain(uint id : SV_VertexID, out float4 position : SV_Position) {
  float2 uv = float2((id << 1) & 2, id & 2);
  position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

// The average of all source pixels that lie in this one.
float4 AverageMain(float4 position : SV_Position) : SV_Target {
  int2 first = int2(position.xy) * g_Size;
  float4 sum = 0.0;
  for (int y = 0; y < g_Size; ++y) {
    for (int x = 0; x < g_Size; ++x) sum += g_Source.Load(int3(first + int2(x, y), 0));
  }
  return sum / float(g_Size * g_Size);
}
)";

}  // namespace

bool GroundCopyPass::Init(nrhi::Device& device) {
  if (!pass_.Init(device, "ground copy", kHlsl, sizeof(int32_t))) return false;
  pipeline_ = pass_.CreatePipeline(device, "AverageMain", kFormat);
  return pipeline_ != nullptr;
}

void GroundCopyPass::Copy(nrhi::Cmd& cmd, nrhi::TextureView* from, nrhi::Texture* to) {
  for (uint32_t level = 0; level < kLevels; ++level) {
    const int32_t size = 1 << level;
    cmd.SetRenderTargetLevel(to, level);
    pass_.DrawToTarget(cmd, to->width() >> level, to->height() >> level, pipeline_,
                       {from, from, from}, &size);
  }
}

}  // namespace moto::native

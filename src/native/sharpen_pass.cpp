// Native renderer: sharpening. See sharpen_pass.h.

#include "native/sharpen_pass.h"

// AMD's headers as text, embedded by CMake.
extern const char kFfxAHlsl[];
extern const char kFfxFsr1Hlsl[];

namespace moto::native {
namespace nrhi = rex::gpu::nrhi;
namespace {

constexpr nrhi::Format kFormat = nrhi::Format::kR10G10B10A2_UNORM;

constexpr const char* kSetupHlsl = R"(
cbuffer Constants : register(b0) { float g_Strength; };
Texture2D g_Source : register(t0);

// What AMD's function reads the picture through.
AF4 FsrRcasLoadF(ASU2 p) {
  int2 size;
  g_Source.GetDimensions(size.x, size.y);
  return saturate(g_Source.Load(int3(clamp(p, 0, size - 1), 0)));
}
void FsrRcasInputF(inout AF1 r, inout AF1 g, inout AF1 b) {}  // already gamma-encoded
)";

constexpr const char* kEntryPointsHlsl = R"(
void VsMain(uint id : SV_VertexID, out float4 position : SV_Position) {
  float2 uv = float2((id << 1) & 2, id & 2);
  position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}
// The first constant is what the sharpening is multiplied by. AMD's own setup gives
// it in stops, which never reach 0.
float4 SharpenMain(float4 position : SV_Position) : SV_Target {
  float3 color;
  FsrRcasF(color.r, color.g, color.b, uint2(position.xy), uint4(asuint(g_Strength), 0, 0, 0));
  return float4(color, 1.0);
}
)";

}  // namespace

bool SharpenPass::Init(nrhi::Device& device) {
  hlsl_ = std::string("#define A_GPU 1\n#define A_HLSL 1\n") + kFfxAHlsl +
          "\n#define FSR_RCAS_F 1\n" + kSetupHlsl + kFfxFsr1Hlsl + kEntryPointsHlsl;
  if (!pass_.Init(device, "sharpen", hlsl_.c_str(), sizeof(float))) return false;
  pipeline_ = pass_.CreatePipeline(device, "SharpenMain", kFormat);
  return pipeline_ != nullptr;
}

nrhi::TextureView* SharpenPass::Sharpen(nrhi::Device& device, nrhi::Cmd& cmd,
                                        nrhi::TextureView* source, uint32_t width,
                                        uint32_t height, float strength) {
  if (!pipeline_ || !image_.Resize(device, width, height, kFormat)) return nullptr;
  pass_.Draw(cmd, image_, pipeline_, {source, source, source}, &strength);
  return image_.view;
}

}  // namespace moto::native

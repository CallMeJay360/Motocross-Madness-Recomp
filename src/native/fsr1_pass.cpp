// Native renderer: AMD FidelityFX Super Resolution 1. See fsr1_pass.h.

#include "native/fsr1_pass.h"

#include <cmath>
#include <cstdlib>

// AMD's headers also build as C++, for the function that sets up the shader's
// constants.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#define A_CPU 1
#include <ffx_a.h>
#include <ffx_fsr1.h>
#pragma clang diagnostic pop

// The same headers as text for the shader, embedded by CMake.
extern const char kFfxAHlsl[];
extern const char kFfxFsr1Hlsl[];

namespace moto::native {
namespace nrhi = rex::gpu::nrhi;
namespace {

constexpr nrhi::Format kFormat = nrhi::Format::kR10G10B10A2_UNORM;
constexpr uint32_t kConstantCount = 16;

constexpr const char* kSetupHlsl = R"(
cbuffer Constants : register(b0) { uint4 g_Con0, g_Con1, g_Con2, g_Con3; };
Texture2D g_Source : register(t0);
SamplerState g_Linear : register(s1);

// What AMD's function reads the picture through.
AF4 FsrEasuRF(AF2 p) { return g_Source.GatherRed(g_Linear, p); }
AF4 FsrEasuGF(AF2 p) { return g_Source.GatherGreen(g_Linear, p); }
AF4 FsrEasuBF(AF2 p) { return g_Source.GatherBlue(g_Linear, p); }
)";

constexpr const char* kEntryPointsHlsl = R"(
void VsMain(uint id : SV_VertexID, out float4 position : SV_Position) {
  float2 uv = float2((id << 1) & 2, id & 2);
  position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}
float4 UpscaleMain(float4 position : SV_Position) : SV_Target {
  float3 color;
  FsrEasuF(color, uint2(position.xy), g_Con0, g_Con1, g_Con2, g_Con3);
  return float4(color, 1.0);
}
)";

}  // namespace

bool Fsr1Pass::Init(nrhi::Device& device) {
  hlsl_ = std::string("#define A_GPU 1\n#define A_HLSL 1\n") + kFfxAHlsl +
          "\n#define FSR_EASU_F 1\n" + kSetupHlsl + kFfxFsr1Hlsl + kEntryPointsHlsl;
  if (!pass_.Init(device, "fsr1", hlsl_.c_str(), kConstantCount * sizeof(uint32_t))) return false;
  pipeline_ = pass_.CreatePipeline(device, "UpscaleMain", kFormat);
  return pipeline_ != nullptr;
}

nrhi::TextureView* Fsr1Pass::Upscale(nrhi::Device& device, nrhi::Cmd& cmd,
                                     nrhi::TextureView* source, uint32_t source_width,
                                     uint32_t source_height, uint32_t width, uint32_t height) {
  if (!pipeline_ || !image_.Resize(device, width, height, kFormat)) return nullptr;
  uint32_t constants[kConstantCount] = {};
  FsrEasuCon(&constants[0], &constants[4], &constants[8], &constants[12], float(source_width),
             float(source_height), float(source_width), float(source_height), float(width),
             float(height));
  pass_.Draw(cmd, image_, pipeline_, {source, source, source}, constants);
  return image_.view;
}

}  // namespace moto::native

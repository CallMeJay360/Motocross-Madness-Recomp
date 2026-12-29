// Native renderer: temporal anti-aliasing. See temporal_aa.h.

#include "native/temporal_aa.h"

namespace moto::native {
namespace nrhi = rex::gpu::nrhi;
namespace {

constexpr nrhi::Format kFormat = nrhi::Format::kR16G16B16A16_FLOAT;

// Matches the shader's constant buffer.
struct Constants {
  float size[2];
  float shift[2];
  float has_history;
};

constexpr const char* kHlsl = R"(
cbuffer Constants : register(b0) {
  float2 g_Size;
  float2 g_Shift;  // pixels
  float g_HasHistory;
};
Texture2D<float4> g_Picture : register(t0);
Texture2D<float4> g_Motion : register(t1);
Texture2D<float4> g_History : register(t2);
SamplerState g_Point : register(s0);
SamplerState g_Linear : register(s1);

void VsMain(uint id : SV_VertexID, out float4 position : SV_Position) {
  float2 uv = float2((id << 1) & 2, id & 2);
  position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

// Brightness and two color differences: the eye and the limits below care most
// about brightness.
float3 ToYcocg(float3 c) {
  return float3(dot(c, float3(0.25, 0.5, 0.25)), dot(c, float3(0.5, 0.0, -0.5)),
                dot(c, float3(-0.25, 0.5, -0.25)));
}
float3 FromYcocg(float3 c) {
  return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

// Bicubic (Catmull-Rom) in five bilinear samples, leaving out the corners, which
// hardly count (Jorge Jimenez's way). Bilinear alone would blur the picture a
// little more each time.
float3 SampleHistory(float2 uv) {
  float2 at = uv * g_Size;
  float2 center = floor(at - 0.5) + 0.5;
  float2 f = at - center;
  float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
  float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
  float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
  float2 w3 = f * f * (-0.5 + 0.5 * f);
  float2 w12 = w1 + w2;
  float2 p0 = (center - 1.0) / g_Size;
  float2 p12 = (center + w2 / w12) / g_Size;
  float2 p3 = (center + 2.0) / g_Size;
  float3 sum = g_History.SampleLevel(g_Linear, float2(p12.x, p0.y), 0.0).rgb * (w12.x * w0.y);
  sum += g_History.SampleLevel(g_Linear, float2(p0.x, p12.y), 0.0).rgb * (w0.x * w12.y);
  sum += g_History.SampleLevel(g_Linear, p12, 0.0).rgb * (w12.x * w12.y);
  sum += g_History.SampleLevel(g_Linear, float2(p3.x, p12.y), 0.0).rgb * (w3.x * w12.y);
  sum += g_History.SampleLevel(g_Linear, float2(p12.x, p3.y), 0.0).rgb * (w12.x * w3.y);
  float weights = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
  return max(sum / weights, 0.0);
}

float4 BlendMain(float4 position : SV_Position) : SV_Target {
  int2 pixel = int2(position.xy);
  float3 mean = 0.0, squares = 0.0, now = 0.0;
  float weights = 0.0;
  float4 motion = 0.0;
  motion.w = -1.0;
  for (int y = -1; y <= 1; ++y) {
    for (int x = -1; x <= 1; ++x) {
      int2 at = clamp(pixel + int2(x, y), 0, int2(g_Size) - 1);
      float3 color = ToYcocg(g_Picture.Load(int3(at, 0)).rgb);
      mean += color;
      squares += color * color;
      // The neighbour shows the scene at its own place minus the shift; what is
      // close to this pixel's middle counts most.
      float2 away = float2(x, y) - g_Shift;
      float weight = exp(-4.0 * dot(away, away));
      now += color * weight;
      weights += weight;
      // The nearest surface's motion, so an edge moves along with its object.
      float4 there = g_Motion.SampleLevel(g_Point, (float2(at) + 0.5) / g_Size, 0.0);
      if (there.w > motion.w) motion = there;
    }
  }
  mean /= 9.0;
  now /= weights;
  float2 before = position.xy / g_Size + motion.xy;
  if (g_HasHistory == 0.0 || any(before < 0.0) || any(before > 1.0)) {
    return float4(FromYcocg(now), 1.0);
  }

  // Holds the old color to the range of the ones around the pixel.
  static const float kRange = 1.25;  // standard deviations
  float3 reach = kRange * sqrt(max(squares / 9.0 - mean * mean, 0.0)) + 0.002;
  float3 old = ToYcocg(SampleHistory(before)) - mean;
  float3 outside = abs(old) / reach;
  old = mean + old / max(1.0, max(outside.x, max(outside.y, outside.z)));

  // Brighter colors count less, or single bright points would flicker.
  static const float kNewPart = 0.1, kNewPartFast = 0.2, kFast = 40.0;  // pixels
  float part = lerp(kNewPart, kNewPartFast, saturate(length(motion.xy * g_Size) / kFast));
  float new_weight = part / (1.0 + now.x);
  float old_weight = (1.0 - part) / (1.0 + old.x);
  float3 result = (now * new_weight + old * old_weight) / (new_weight + old_weight);
  return float4(max(FromYcocg(result), 0.0), 1.0);
}
)";

// The Halton sequence: the first points already spread evenly between 0 and 1.
float Halton(uint32_t index, uint32_t base) {
  float result = 0.0f, part = 1.0f;
  for (; index; index /= base) {
    part /= float(base);
    result += part * float(index % base);
  }
  return result;
}

}  // namespace

bool TemporalAaPass::Init(nrhi::Device& device) {
  if (!pass_.Init(device, "temporal_aa", kHlsl, sizeof(Constants))) return false;
  blend_ = pass_.CreatePipeline(device, "BlendMain", kFormat);
  return blend_ != nullptr;
}

TemporalAaPass::Shift TemporalAaPass::NextShift(uint32_t shifts) {
  next_shift_ = next_shift_ % shifts + 1;
  return {Halton(next_shift_, 2) - 0.5f, Halton(next_shift_, 3) - 0.5f};
}

nrhi::TextureView* TemporalAaPass::Blend(nrhi::Device& device, nrhi::Cmd& cmd,
                                         nrhi::TextureView* picture, nrhi::TextureView* motion,
                                         uint32_t width, uint32_t height, const Shift& shift) {
  if (!blend_) return nullptr;
  const EffectImage& old = images_[latest_];
  if (old.texture && (old.texture->width() != width || old.texture->height() != height)) Forget();
  if (!images_[0].Resize(device, width, height, kFormat) ||
      !images_[1].Resize(device, width, height, kFormat)) {
    Forget();
    return nullptr;
  }
  Constants constants{};
  constants.size[0] = float(width);
  constants.size[1] = float(height);
  constants.shift[0] = shift.x;
  constants.shift[1] = shift.y;
  constants.has_history = has_history_ ? 1.0f : 0.0f;
  const uint32_t next = 1 - latest_;
  pass_.Draw(cmd, images_[next], blend_, {picture, motion, images_[latest_].view}, &constants);
  latest_ = next;
  has_history_ = true;
  return images_[latest_].view;
}

}  // namespace moto::native

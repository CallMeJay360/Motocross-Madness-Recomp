// Native renderer: ambient occlusion. See ambient_occlusion.h.
//
// Steps of SSAO:
//   1. Distance: the depth of every other pixel, as meters from the camera.
//   2. Occlude: 12 points on a spiral around each pixel; the ones above its
//      surface and close by block light. The spiral is turned per pixel, which
//      trades banding for fine noise.
//   3. Blur: smooths the noise away, across and then down, without mixing
//      surfaces at different distances.
//   4. Apply: multiplies the full-size picture, taking the half-size result from
//      the neighbours that lie on the same surface.

#include "native/ambient_occlusion.h"

namespace moto::native {
namespace nrhi = rex::gpu::nrhi;
namespace {

constexpr nrhi::Format kDistanceFormat = nrhi::Format::kR32_FLOAT;
constexpr nrhi::Format kOcclusionFormat = nrhi::Format::kR8_UNORM;

// Matches the shaders' constant buffer.
struct Constants {
  int32_t size[2];
  float view_slope[2];
  float depth[2];
  float radius_to_screen;
  float most_radius;
  float neg_inv_r2;
  float intensity;
  float fade_start;
  float fade_end;
  int32_t step[2];
};

constexpr const char* kHlsl = R"(
cbuffer Constants : register(b0) {
  int2 g_Size;        // of the half-size images
  float2 g_ViewSlope; // half the view's width and height, 1 m from the camera
  float2 g_Depth;     // turns stored depth into meters
  float g_RadiusToScreen;  // the radius in half-size pixels, 1 m from the camera
  float g_MostRadius;      // half-size pixels
  float g_NegInvR2;        // -1 / radius squared, meters
  float g_Intensity;
  float g_FadeStart;  // meters
  float g_FadeEnd;
  int2 g_Step;        // blur direction
};
Texture2D<float> g_SceneDepth : register(t0);
Texture2D<float> g_Distance : register(t1);
Texture2D<float> g_Occlusion : register(t2);

static const int kPoints = 12;
static const float kTurns = 5.0;        // of the spiral; shares no factor with kPoints
static const float kSky = 1e6;

void VsMain(uint id : SV_VertexID, out float4 position : SV_Position) {
  float2 uv = float2((id << 1) & 2, id & 2);
  position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

float Meters(float depth) {
  return depth > 0.0 ? g_Depth.y / (g_Depth.x - depth) : kSky;  // 0: nothing drawn there
}
float DistanceAt(int2 pixel) { return g_Distance.Load(int3(clamp(pixel, 0, g_Size - 1), 0)); }

// Where a half-size pixel's surface is: right, up, away from the camera.
float3 PositionAt(int2 pixel) {
  pixel = clamp(pixel, 0, g_Size - 1);
  float away = DistanceAt(pixel);
  float2 view = (float2(pixel) + 0.5) / float2(g_Size) * float2(2.0, -2.0) + float2(-1.0, 1.0);
  return float3(view * g_ViewSlope * away, away);
}

float DistanceMain(float4 position : SV_Position) : SV_Target {
  return Meters(g_SceneDepth.Load(int3(int2(position.xy) * 2, 0)));
}

// How much a surface's neighbour in one direction differs from it, taken on the
// side that is closer in depth: the other may belong to something else.
float3 Slope(float3 center, int2 pixel, int2 step) {
  float3 after = PositionAt(pixel + step) - center;
  float3 before = center - PositionAt(pixel - step);
  return abs(after.z) < abs(before.z) ? after : before;
}

float OccludeMain(float4 position : SV_Position) : SV_Target {
  int2 pixel = int2(position.xy);
  float3 center = PositionAt(pixel);
  if (center.z >= g_FadeEnd) return 1.0;
  float3 normal = normalize(cross(Slope(center, pixel, int2(1, 0)), Slope(center, pixel, int2(0, 1))));
  if (dot(normal, center) > 0.0) normal = -normal;  // towards the camera

  float radius = min(g_RadiusToScreen / center.z, g_MostRadius);
  // Interleaved gradient noise (Jorge Jimenez): evenly spread turns.
  float turn = frac(52.9829189 * frac(dot(position.xy, float2(0.06711056, 0.00583715))));
  static const float kTau = 6.2831853;
  // Points barely above the surface are flat ground seen through rounding.
  static const float kFlat = 0.12;
  float blocked = 0.0;
  for (int i = 0; i < kPoints; ++i) {
    float along = (float(i) + 0.5) / float(kPoints);
    float angle = (along * kTurns + turn) * kTau;
    float2 offset = float2(cos(angle), sin(angle)) * max(along * radius, 1.0);
    float3 to = PositionAt(pixel + int2(round(offset))) - center;
    float length2 = dot(to, to);
    float above = dot(to, normal) / sqrt(max(length2, 1e-6));
    float nearby = saturate(1.0 + length2 * g_NegInvR2);
    blocked += saturate((above - kFlat) / (1.0 - kFlat)) * nearby;
  }
  static const float kStrength = 2.0;  // darkens the foot of a wall to 70-80%
  float fade = saturate((g_FadeEnd - center.z) / (g_FadeEnd - g_FadeStart));
  return saturate(1.0 - blocked / float(kPoints) * kStrength * g_Intensity * fade);
}

// 1 for a neighbour on the same surface, 0 for one well in front or behind.
float SameSurface(float a, float b) {
  static const float kTolerance = 0.04;  // of the distance
  return saturate(1.0 - abs(a - b) / (min(a, b) * kTolerance));
}

float BlurMain(float4 position : SV_Position) : SV_Target {
  static const float kWeights[4] = {0.22, 0.19, 0.13, 0.07};
  int2 pixel = int2(position.xy);
  float center = DistanceAt(pixel);
  float sum = g_Occlusion.Load(int3(pixel, 0)) * kWeights[0];
  float weights = kWeights[0];
  for (int i = -3; i <= 3; ++i) {
    if (i == 0) continue;
    int2 neighbour = clamp(pixel + g_Step * i, 0, g_Size - 1);
    float weight = kWeights[abs(i)] * SameSurface(center, DistanceAt(neighbour));
    sum += g_Occlusion.Load(int3(neighbour, 0)) * weight;
    weights += weight;
  }
  return sum / weights;
}

float4 ApplyMain(float4 position : SV_Position) : SV_Target {
  float away = Meters(g_SceneDepth.Load(int3(position.xy, 0)));
  if (away >= g_FadeEnd) discard;
  // Half-size pixels hold the depth of full-size pixels 0, 2, 4...
  float2 place = (position.xy - 0.5) * 0.5;
  int2 first = int2(floor(place));
  float2 part = place - float2(first);
  float sum = 0.0, weights = 0.0;
  for (int i = 0; i < 4; ++i) {
    int2 corner = int2(i & 1, i >> 1);
    int2 pixel = clamp(first + corner, 0, g_Size - 1);
    float2 share = corner ? part : 1.0 - part;
    // A trace of every neighbour keeps thin objects that match none defined.
    float weight = (share.x * share.y + 0.01) * (SameSurface(away, DistanceAt(pixel)) + 0.001);
    sum += g_Occlusion.Load(int3(pixel, 0)) * weight;
    weights += weight;
  }
  float light = sum / weights;
  return float4(light, light, light, 1.0);
}
)";

}  // namespace

DepthToMeters DepthToMetersFor(const float* projection) {
  // The projection gives z / w = towards * m22 + m32 / meters (towards: 1, or -1
  // when the camera looks down its -z axis), and the viewport stores 1 minus that.
  const float towards = projection[11];
  return {1.0f - towards * projection[10], projection[14]};
}

bool SsaoPass::Init(nrhi::Device& device) {
  if (!pass_.Init(device, "ssao", kHlsl, sizeof(Constants))) return false;
  distance_ = pass_.CreatePipeline(device, "DistanceMain", kDistanceFormat);
  occlude_ = pass_.CreatePipeline(device, "OccludeMain", kOcclusionFormat);
  blur_ = pass_.CreatePipeline(device, "BlurMain", kOcclusionFormat);
  return distance_ && occlude_ && blur_;
}

void SsaoPass::Draw(nrhi::Device& device, nrhi::Cmd& cmd, const OcclusionScene& scene,
                    float intensity) {
  if (!distance_ || !occlude_ || !blur_) return;
  const float* projection = scene.projection;
  if (projection[0] == 0.0f || projection[5] == 0.0f) return;  // no camera seen yet
  if (!apply_ || apply_format_ != scene.color->format()) {
    apply_format_ = scene.color->format();
    apply_ = pass_.CreateMultiplyPipeline(device, "ApplyMain", apply_format_);
  }
  const uint32_t width = (scene.width + 1) / 2, height = (scene.height + 1) / 2;
  if (!apply_ || !distances_.Resize(device, width, height, kDistanceFormat) ||
      !occlusion_.Resize(device, width, height, kOcclusionFormat) ||
      !blurred_.Resize(device, width, height, kOcclusionFormat)) {
    return;
  }

  const DepthToMeters to_meters = DepthToMetersFor(projection);
  Constants constants{};
  constants.size[0] = int32_t(width);
  constants.size[1] = int32_t(height);
  constants.view_slope[0] = 1.0f / projection[0];
  constants.view_slope[1] = 1.0f / projection[5];
  constants.depth[0] = to_meters.offset;
  constants.depth[1] = to_meters.scale;
  constants.radius_to_screen = kOcclusionRadius * projection[5] * float(height) * 0.5f;
  constants.most_radius = kOcclusionMostRadius * float(height);
  constants.neg_inv_r2 = -1.0f / (kOcclusionRadius * kOcclusionRadius);
  constants.intensity = intensity;
  constants.fade_start = kOcclusionFadeStart;
  constants.fade_end = kOcclusionFadeEnd;

  cmd.Barrier(scene.depth, nrhi::ResourceState::kDepthWrite,
              nrhi::ResourceState::kPixelShaderResource);
  // Slots a step doesn't read hold the scene's depth.
  nrhi::TextureView* const depth = scene.depth_view;
  pass_.Draw(cmd, distances_, distance_, {depth, depth, depth}, &constants);
  pass_.Draw(cmd, occlusion_, occlude_, {depth, distances_.view, depth}, &constants);
  constants.step[0] = 1;
  pass_.Draw(cmd, blurred_, blur_, {depth, distances_.view, occlusion_.view}, &constants);
  constants.step[0] = 0;
  constants.step[1] = 1;
  pass_.Draw(cmd, occlusion_, blur_, {depth, distances_.view, blurred_.view}, &constants);

  cmd.SetRenderTargets(scene.color, nullptr);
  pass_.DrawToTarget(cmd, scene.width, scene.height, apply_,
                     {depth, distances_.view, occlusion_.view}, &constants);
  cmd.Barrier(scene.depth, nrhi::ResourceState::kPixelShaderResource,
              nrhi::ResourceState::kDepthWrite);
  cmd.FlushBarriers();
}

}  // namespace moto::native

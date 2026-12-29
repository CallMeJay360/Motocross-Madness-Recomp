// Native renderer: choice of sun shadow filters. See shadow_filter.h.

#include "native/shadow_filter.h"

#include <regex>
#include <vector>

#include "native/shader_edit.h"

namespace moto::native {
namespace {

// The filters. Depths are the shadow map's: larger is further from the sun, 1
// is an empty texel. Sizes are in meters in the world, so a shadow looks
// equally soft near and far and at every shadow quality; the rows of the
// world-to-shadow-map matrix convert them.
constexpr char kFilterHlsl[] = R"(
static const uint kFilterSharp = 1, kFilterSoft = 2, kFilterPcss = 3;

struct ShadowMap {
  Texture2D<float4> map;
  SamplerState map_sampler;
  float2 size;            // texels
  float2 uv;              // the pixel's place in the map
  float2x2 uv_per_meter;  // for a step across the sunlight: a row for each direction
  float depth;            // the pixel's own
  float depth_per_meter;
  float lit_depth;        // a texel at least this deep lights the pixel,
  float lit_slope;        // less this for every meter between the two
};

// How lit the pixel would be at uv, 0 to 1: four texels compared, then blended.
float LitAt(ShadowMap s, float2 uv, float depth) {
  float2 position = uv * s.size - 0.5;
  float2 corner = floor(position);
  float2 blend = position - corner;
  float4 lit = s.map.GatherRed(s.map_sampler, (corner + 1.0) / s.size) >= depth;
  return lerp(lerp(lit.w, lit.z, blend.x), lerp(lit.x, lit.y, blend.x), blend.y);
}

// Point i of count, spread evenly over a disc of radius 1 and turned by angle.
float2 DiscPoint(uint i, uint count, float angle) {
  const float kGoldenAngle = 2.39996323;
  float a = i * kGoldenAngle + angle;
  return sqrt((i + 0.5) / count) * float2(cos(a), sin(a));
}

// The sum over points first, first + step, ... of count in a disc around the pixel. Points
// further out are compared closer to the sun, or sloped surfaces would shade themselves.
float SumInDisc(ShadowMap s, float radius, uint first, uint step, uint count, float angle) {
  float lit = 0.0;
  for (uint i = first; i < count; i += step) {
    float2 offset = DiscPoint(i, count, angle) * radius;
    lit += LitAt(s, s.uv + mul(offset, s.uv_per_meter), s.lit_depth - length(offset) * s.lit_slope);
  }
  return lit;
}

// How much of the disc is lit. Most pixels are all lit or all shaded, which every third
// point shows; only the edges of shadows need the others.
float LitInDisc(ShadowMap s, float radius, float angle) {
  // More points where nothing blends the dots of several pictures away.
  const bool blended = (g_ShadowFilter >> 8) != 0;
  const uint kPoints = blended ? 24 : 40, kStep = blended ? 3 : 4;
  float lit = SumInDisc(s, radius, 0, kStep, kPoints, angle);
  if (lit == 0.0 || lit == kPoints / kStep) return lit * kStep / kPoints;
  for (uint first = 1; first < kStep; ++first) {
    lit += SumInDisc(s, radius, first, kStep, kPoints, angle);
  }
  return lit / kPoints;
}

// How far a step of a meter across the sunlight moves in the map. The map's own two
// directions can't be used for this: in the world they may lie close together (the
// shadow camera is slanted a lot in the main menu), which would stretch the disc to
// several meters and blur shadows away.
float2x2 UvPerMeter(float2 uv, float4 row_x, float4 row_y, float4 row_w, float w) {
  float3 u_step = (row_x.xyz - uv.x * row_w.xyz) / w;
  float3 v_step = (row_y.xyz - uv.y * row_w.xyz) / w;
  float3 sun = normalize(cross(u_step, v_step));  // the way that doesn't move in the map
  float3 across = normalize(cross(sun, abs(sun.y) < 0.9 ? float3(0, 1, 0) : float3(1, 0, 0)));
  float3 along = cross(sun, across);
  return float2x2(dot(u_step, across), dot(v_step, across), dot(u_step, along),
                  dot(v_step, along));
}

// Looks for what shades the pixel, in four texels around each point. Returns the average
// distance to it in meters, and in shaded how much of the disc it covers, 0 to 1.
float ShadeDistance(ShadowMap s, float radius, float angle, out float shaded) {
  const uint kPoints = 8;
  float sum = 0.0, found = 0.0;
  for (uint i = 0; i < kPoints; ++i) {
    float2 offset = DiscPoint(i, kPoints, angle) * radius;
    float4 depths = s.map.GatherRed(s.map_sampler, s.uv + mul(offset, s.uv_per_meter));
    float4 shades = depths < s.lit_depth - length(offset) * s.lit_slope;
    sum += dot(shades, max(s.depth - depths, 0.0));
    found += dot(shades, 1.0);
  }
  shaded = found / (kPoints * 4);
  return found > 0.0 ? sum / found / s.depth_per_meter : 0.0;
}

// game: how lit the game finds the pixel (scenery: its four comparisons, whose
// blend weights add up to 1, so four equal values make that value the result).
// row_*: the world-to-shadow-map matrix; row_z gives the depth negated.
// ground: what is in the map shades the ground, whatever its depth. The map
// only holds what is above the ground, and the game does the same.
float4 FilterShadow(float4 game, uint map, uint map_sampler, float4 position, float4 row_x,
                    float4 row_y, float4 row_z, float4 row_w, float2 pixel, bool ground) {
  uint filter = g_ShadowFilter & 0xFF;
  if (filter == 0) return game;
  float w = dot(position, row_w);
  ShadowMap s;
  s.uv = float2(dot(position, row_x), dot(position, row_y)) / w;
  if (any(s.uv != saturate(s.uv))) return game;
  s.map = g_Texture2DDescriptorHeap[map];
  s.map_sampler = g_Samplers[map_sampler & 15];
  s.map.GetDimensions(s.size.x, s.size.y);
  s.uv_per_meter = UvPerMeter(s.uv, row_x, row_y, row_w, w);
  s.depth = -dot(position, row_z);
  s.depth_per_meter = length(row_z.xyz);
  const float kNearlyEmpty = 0.99999;
  s.lit_depth = ground ? kNearlyEmpty : s.depth;
  s.lit_slope = ground ? 0.0 : s.depth_per_meter;

  if (filter == kFilterSharp) {
    const float kContrast = 3.0;
    return saturate((LitAt(s, s.uv, s.lit_depth) - 0.5) * kContrast + 0.5);
  }
  // Each pixel turns the disc differently, which hides its single points.
  pixel += 5.588238 * (g_ShadowFilter >> 8);
  float angle = 6.2831853 * frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
  if (filter == kFilterSoft) {
    const float kRadius = 0.12;
    return LitInDisc(s, kRadius, angle);
  }
  // PCSS: the further away what shades the pixel, the softer the shadow. Where the search
  // finds nothing, the smallest disc is checked too: it can miss thin objects.
  const float kSoftnessPerMeter = 0.02;  // about twice the real sun's
  const float kSmallest = 0.02, kLargest = 0.3;
  float shaded;
  float distance = ShadeDistance(s, kLargest, angle, shaded);
  if (shaded == 1.0) return 0.0;
  if (shaded == 0.0) return SumInDisc(s, kSmallest, 0, 1, 4, angle) / 4;
  return LitInDisc(s, clamp(distance * kSoftnessPerMeter, kSmallest, kLargest), angle);
}

)";

std::vector<std::string> Lines(const std::string& text) {
  std::vector<std::string> lines;
  size_t from = 0;
  while (from < text.size()) {
    size_t end = text.find('\n', from);
    if (end == std::string::npos) end = text.size();
    lines.push_back(text.substr(from, end - from));
    from = end + 1;
  }
  return lines;
}

// The shadow map and matrix the scenery's and riders' shaders have.
constexpr char kMapArguments[] =
    "detail_shadow_map_sampler_Texture2DDescriptorIndex, "
    "detail_shadow_map_sampler_SamplerDescriptorIndex, ";
constexpr char kMatrixArguments[] =
    ", shadow_proj_detail_matrices(0), shadow_proj_detail_matrices(1), "
    "shadow_proj_detail_matrices(2), shadow_proj_detail_matrices(3), iPos.xy, false)";

// Scenery. Looks for, in order:
//   rA.x = dot(rP.wzxy, shadow_proj_detail_matrices(3).wzxy);    the position
//   rT.x = tfetchLod2D(detail_shadow_map_sampler..., ...)        four times
//   rB.xyzw = rT.xyzw >= -rD.wwww;                               the comparison
// and keeps the position until the comparison, as the shader may reuse its
// register.
bool FilterScenery(std::string& body) {
  static const std::regex kPosition(
      R"(\s*r\d+\.[xyzw] = dot\((r\d+)\.wzxy, shadow_proj_detail_matrices\(3\)\.wzxy\);.*)");
  static const std::regex kSample(
      R"(\s*(r\d+)\.[xyzw] = tfetchLod2D\(detail_shadow_map_sampler_\w+, \w+, r\d+\.\w\w, float2\(-?0\.5, -?0\.5\), 0\.0\)\.x;.*)");
  static const std::regex kCompare(R"(\s*(r\d+\.xyzw) = ((r\d+)\.xyzw >= -r\d+\.\w+);.*)");
  constexpr int kSamples = 4;
  int samples = 0;
  bool position_found = false, compared = false;
  std::string samples_register, result;
  for (const std::string& line : Lines(body)) {
    std::smatch match;
    if (!position_found && std::regex_match(line, match, kPosition)) {
      position_found = true;
      result += "\tshadowPosition = " + match[1].str() + ";\n";
    } else if (std::regex_match(line, match, kSample)) {
      if (samples++ && match[1] != samples_register) return false;
      samples_register = match[1];
    } else if (samples == kSamples && !compared && std::regex_match(line, match, kCompare) &&
               match[3] == samples_register) {
      compared = true;
      result += "\t" + match[1].str() + " = FilterShadow(float4(" + match[2].str() + "), " +
                kMapArguments + "shadowPosition" + kMatrixArguments + ";\n";
      continue;
    }
    result += line + "\n";
  }
  const size_t declarations = result.find("{\n");
  if (!position_found || samples != kSamples || !compared || declarations == std::string::npos) {
    return false;
  }
  result.insert(declarations + 2, "\tfloat4 shadowPosition = 0.0;\n");
  body = result;
  return true;
}

// Riders. r1.z ends up as how shaded the pixel is.
constexpr uint64_t kRiderPixelShader = 0x267FC04E29D1EB45;
bool FilterRider(std::string& body) {
  return InsertBefore(body, "r1.w = -r1.z * c254.z + c254.z;",
                      std::string("\tr1.z = 1.0 - FilterShadow(1.0 - r1.z, ") + kMapArguments +
                          "iTexCoord9" + kMatrixArguments + ".x;\n");
}

// The ground. r1.x is how shaded the pixel is, from the blurred map.
bool FilterGround(std::string& body) {
  constexpr char kPointClampSampler[] = "1";  // as SamplerIndex in scene_pass.cpp
  return InsertBefore(body, "ps = c254.z - r1.x;",
                      "\tr1.x = 1.0 - FilterShadow(1.0 - r1.x, " +
                          std::to_string(kGroundShadowMapSlot) + ", " + kPointClampSampler +
                          ", float4(iTexCoord0.xyz, 1.0), g_SunShadowMatrix[0], "
                          "g_SunShadowMatrix[1], g_SunShadowMatrix[2], g_SunShadowMatrix[3], "
                          "iPos.xy, true).x;\n");
}

}  // namespace

bool AddShadowFilter(uint64_t shader, std::string& hlsl) {
  if (hlsl.find("shadow_map_sampler_") == std::string::npos) return false;
  // The filters go before main and the attribute above it.
  const size_t main_start = hlsl.rfind("void main(");
  const size_t filters_at = hlsl.rfind("#ifndef __spirv__\n[shader(", main_start);
  if (main_start == std::string::npos || filters_at == std::string::npos) return false;
  std::string body = hlsl.substr(main_start);
  const bool changed = shader == kGroundPixelShader  ? FilterGround(body)
                       : shader == kRiderPixelShader ? FilterRider(body)
                                                     : FilterScenery(body);
  if (!changed) return false;
  hlsl = hlsl.substr(0, filters_at) + kFilterHlsl +
         hlsl.substr(filters_at, main_start - filters_at) + body;
  return true;
}

}  // namespace moto::native

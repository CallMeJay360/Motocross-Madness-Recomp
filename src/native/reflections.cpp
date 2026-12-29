// Native renderer: screen space reflections. See reflections.h.

#include "native/reflections.h"

#include <iterator>
#include <regex>
#include <string_view>
#include <utility>

#include "native/shader_edit.h"

namespace moto::native {
namespace {

constexpr uint64_t kRiderPixelShader = 0x267FC04E29D1EB45;
constexpr uint64_t kWaterPixelShader = 0xF8DD7B31720DB759;  // lakes and puddles
constexpr uint64_t kSeaPixelShader = 0xA08DA5D9C11B0E31;

bool IsWater(uint64_t shader) { return shader == kWaterPixelShader || shader == kSeaPixelShader; }

// Solid materials that reflect, with the constant register whose x is their strength. Only
// bikes and riders: trucks, windows, ice and scenery keep the game's own reflections.
struct Material {
  uint64_t shader;
  uint32_t strength_register;
};
constexpr Material kMaterials[] = {
    {0x91C1D7523C122C82, 11},  // bikes
    {kRiderPixelShader, 8},
};
constexpr float kLeastStrength = 0.1f;  // below it the game's shaders skip reflections

// Points here are relative to the camera, in meters: right, up, ahead.
constexpr char kSearchHlsl[] = R"(
#define NO_SHADOW(...) 1.0  // see DropOwnResult
#define NO_REFLECTION_SEARCHED float4(0.0, 0.0, 0.0, -1.0)

float ReflectionMeters(float depth) {
  return g_ReflectionDepthToMeters.y / (g_ReflectionDepthToMeters.x - depth);
}

// The point a pixel shows. position: SV_Position.
float3 ReflectionPoint(float4 position) {
  float2 screen = position.xy / g_ReflectionSize * float2(2.0, -2.0) + float2(-1.0, 1.0);
  float2 slope = screen / float2(g_ReflectionRight.w, g_ReflectionUp.w);
  return float3(slope, 1.0) * ReflectionMeters(position.z);
}

float3 ReflectionToWorld(float3 v) {
  return v.x * g_ReflectionRight.xyz + v.y * g_ReflectionUp.xyz + v.z * g_ReflectionAhead.xyz;
}

// Where a point is in the picture (0 to 1), and 1 / meters ahead: all three
// change evenly along a straight line on the screen.
float3 ReflectionOnScreen(float3 p) {
  float2 screen = p.xy / p.z * float2(g_ReflectionRight.w, g_ReflectionUp.w);
  return float3(screen * float2(0.5, -0.5) + 0.5, 1.0 / p.z);
}

float3 ReflectionColor(float2 uv) {
  const float kBrightest = 16.0;  // keeps single glaring pixels from sparkling
  Texture2D<float4> color = g_Texture2DDescriptorHeap[REFLECTION_COLOR_SLOT];
  return clamp(color.Load(int3(uv * g_ReflectionSize, 0)).rgb, 0.0, kBrightest);
}

// Reflections fade out towards the edges of the picture.
float ReflectionInside(float2 uv) {
  float2 to_border = min(uv, 1.0 - uv);
  return smoothstep(0.0, 0.08, min(to_border.x, to_border.y));
}

float ReflectionSceneMeters(float2 uv) {
  Texture2D<float4> depth = g_Texture2DDescriptorHeap[REFLECTION_DEPTH_SLOT];
  return ReflectionMeters(depth.Load(int3(uv * g_ReflectionSize, 0)).x);
}

// What a pixel mirrors in this world direction: its color, and in w how sure it
// is (0: not on the screen).
float4 FindReflection(float4 position, float3 world_direction) {
  const float kReach = 100.0, kNearest = 0.35;  // meters
  const int kFewestSteps = 8, kRefinements = 5;
  const float kLongRay = 0.3;  // of the picture: gets all the steps

  float3 start = ReflectionPoint(position);
  float3 direction = normalize(float3(dot(world_direction, g_ReflectionRight.xyz),
                                      dot(world_direction, g_ReflectionUp.xyz),
                                      dot(world_direction, g_ReflectionAhead.xyz)));
  // The screen only shows the front of things: nothing to find looking back.
  float sureness = 1.0 - smoothstep(0.2, 0.7, -direction.z);
  if (sureness <= 0.0 || start.z <= kNearest) return 0.0;

  float reach = direction.z < 0.0 ? min(kReach, (start.z - kNearest) / -direction.z) : kReach;
  float3 from = ReflectionOnScreen(start);
  float3 along = ReflectionOnScreen(start + direction * reach) - from;
  // Stop at the edge of the picture.
  float2 per_axis = max(abs(along.xy), 1e-6);
  float2 to_edge = float2(along.x > 0.0 ? 1.0 - from.x : from.x,
                          along.y > 0.0 ? 1.0 - from.y : from.y) / per_axis;
  along *= saturate(min(to_edge.x, to_edge.y));
  // Short rays on the screen need few steps.
  float most_steps = abs(g_ReflectionAhead.w);
  float length_on_screen = max(abs(along.x), abs(along.y));
  int steps = int(clamp(length_on_screen / kLongRay * most_steps, kFewestSteps, most_steps));

  float before = 0.0, ray_before = start.z;
  [loop] for (int i = 1; i <= steps; ++i) {
    float t = pow(float(i) / steps, 1.5);  // finer close by
    float3 p = from + along * t;
    // The pixel itself and its neighbours don't count.
    if (length((p.xy - from.xy) * g_ReflectionSize) < 1.5) {
      before = t;
      continue;
    }
    float ray = 1.0 / p.z;
    float behind = ray - ReflectionSceneMeters(p.xy);
    // Things are taken to be this thick; rays pass behind them beyond that.
    float thickness = 0.5 + abs(ray - ray_before);
    if (behind > 0.02 + 0.002 * ray && behind < thickness) {
      float after = t;
      [unroll] for (int j = 0; j < kRefinements; ++j) {
        float middle = (before + after) * 0.5;
        float3 q = from + along * middle;
        if (1.0 / q.z > ReflectionSceneMeters(q.xy)) after = middle;
        else before = middle;
      }
      float3 hit = from + along * after;
      sureness *= ReflectionInside(hit.xy);
      float2 slope = (hit.xy * float2(2.0, -2.0) + float2(-1.0, 1.0)) /
                     float2(g_ReflectionRight.w, g_ReflectionUp.w);
      float travelled = length(float3(slope, 1.0) / hit.z - start);
      sureness *= 1.0 - smoothstep(0.7 * kReach, kReach, travelled);
      return float4(ReflectionColor(hit.xy), sureness);
    }
    before = t;
    ray_before = ray;
  }
  // Nothing within reach: what lies in that direction far away, or the sky if
  // the picture has it already.
  if (direction.z <= 0.0) return 0.0;
  float2 far = ReflectionOnScreen(direction).xy;
  if (any(far != saturate(far))) return 0.0;
  const float kSky = 5000.0;  // meters; the sky's depth is the furthest there is
  float meters = ReflectionSceneMeters(far);
  if (meters < kReach || (meters > kSky && g_ReflectionAhead.w < 0.0)) return 0.0;
  return float4(ReflectionColor(far), sureness * ReflectionInside(far));
}

// The same for a surface facing normal (world, either side).
float4 FindReflectionOff(float4 position, float3 normal) {
  float3 view = normalize(ReflectionToWorld(ReflectionPoint(position)));
  return FindReflection(position, reflect(view, normalize(normal)));
}

float4 FindReflectionInWater(float4 position, float3 normal) {
  float3 view = normalize(ReflectionToWorld(ReflectionPoint(position)));
  float3 direction = reflect(view, normalize(normal));
  // Off a wave's far side it can point into the water, where it would find the
  // lakebed. Level ones all end on the far waterline, a grainy line of sand.
  const float kLowest = 0.05;
  direction.y = max(abs(direction.y), kLowest);
  return FindReflection(position, direction);
}

// Water mirrors little from above and nearly everything at a flat angle.
float3 ReflectInWater(float3 water, float4 position, float3 normal, float visible,
                      float4 found) {
  float3 view = normalize(ReflectionToWorld(ReflectionPoint(position)));
  float facing = saturate(abs(dot(view, normalize(normal))));
  float strength = 0.02 + 0.98 * pow(1.0 - facing, 5.0);
  return lerp(water, found.rgb, saturate(found.a) * strength * visible);
}

// What ReflectionStep::kFind left around this pixel. It found one reflection per block of
// pixels; the nearest four are blended, leaving out blocks where none was searched for.
float4 FoundReflection(float4 position) {
  Texture2D<float4> found = g_Texture2DDescriptorHeap[REFLECTION_COLOR_SLOT];
  // Half as many steps, blocks twice as wide: see ReflectionSteps.
  int size = int(MOST_REFLECTION_STEPS / abs(g_ReflectionAhead.w) + 0.5);
  int2 pixel = int2(position.xy);
  float2 place = position.xy / size - 0.5;
  int2 first = int2(floor(place));
  float2 part = place - first;
  float4 sum = 0.0;  // the color times its sureness, and the sureness
  float total = 0.0;
  [unroll] for (int i = 0; i < 4; ++i) {
    int2 corner = int2(i & 1, i >> 1);
    int2 block = first + corner;
    // The middle of the pixel's own block may lie beside the object, the pixel can't.
    int2 at = all(block == pixel / size) ? pixel : block * size + size / 2;
    float4 color = found.Load(int3(clamp(at, 0, int2(g_ReflectionSize) - 1), 0));
    if (color.a < 0.0) continue;
    float2 weights = lerp(1.0 - part, part, float2(corner));
    float weight = weights.x * weights.y;
    sum += float4(color.rgb * color.a, color.a) * weight;
    total += weight;
  }
  return float4(sum.rgb / max(sum.a, 1e-4), sum.a / max(total, 1e-4));
}

)";

// The code between a line's indentation and " = ".
std::string AssignedAt(const std::string& hlsl, size_t equals) {
  const size_t start = hlsl.find_first_not_of('\t', hlsl.rfind('\n', equals) + 1);
  return hlsl.substr(start, equals - start);
}

// Adds a line after the one at.
void InsertAfterLine(std::string& hlsl, size_t at, const std::string& code) {
  hlsl.insert(hlsl.find('\n', at) + 1, code);
}

// A variable at the top of main, for values needed further down.
bool DeclareInMain(std::string& hlsl, const std::string& declaration) {
  const size_t brace = hlsl.find("\n{\n", hlsl.rfind("void main("));
  if (brace == std::string::npos) return false;
  hlsl.insert(brace + 3, declaration);
  return true;
}

// Bikes only mirror where their shine texture is bright: they multiply the reflection by
// max(color * 2 - 1, 0) * ext_material_params.x. Looks for the doubling after the cube map's
// sample, rX.xyz = rC.xyz + rC.xyz, and returns that color; nothing if it isn't there.
std::string ShineColor(const std::string& hlsl, size_t sample) {
  static const std::regex kDoubled(R"(= (r\d+\.[xyzw]{3}) \+ \1;)");
  std::smatch found;
  if (!std::regex_search(hlsl.begin() + sample, hlsl.end(), found, kDoubled)) return {};
  return found[1].str();
}

// Sets screenReflection for a step, on lines of their own. where_seen: a condition before
// the search, or nothing.
// At full resolution; the choice's number is how many times wider a block is than a pixel.
constexpr uint32_t kMostSteps = 32;

std::string GetReflection(ReflectionStep step, const std::string& where_seen,
                          const std::string& search) {
  if (step == ReflectionStep::kShowFound) return "\tscreenReflection = FoundReflection(iPos);\n";
  const std::string code = "\t" + where_seen + "screenReflection = " + search + ";\n";
  if (step != ReflectionStep::kFind) return code;
  return "\tscreenReflection = NO_REFLECTION_SEARCHED;\n" + code +
         "\toC0 = screenReflection;\n\treturn;\n";
}

// For draws that show nothing of the object itself: takes out its result (oC0.xyz and .w,
// not our own oC0), and what would cost the most of it, the shadows (the game's lookups and
// those of shadow_filter.h). The compiler can't tell that these aren't needed, as the
// shader is one big loop.
void DropOwnResult(std::string& hlsl) {
  static const std::regex kResult(R"(\boC0\.[xyzw]+ = [^;]+;)");
  static const std::regex kLookup(R"(= tfetch\w+\(detail_shadow_map_sampler_[^;]+;)");
  const size_t main_start = hlsl.rfind("void main(");
  std::string code = hlsl.substr(main_start);
  code = std::regex_replace(code, kResult, "oC0 = 0.0;");
  code = std::regex_replace(code, kLookup, "= 0.0;");
  constexpr std::string_view kFilter = "FilterShadow(";
  for (size_t at = 0; (at = code.find(kFilter, at)) != std::string::npos;) {
    code.replace(at, kFilter.size(), "NO_SHADOW(");
  }
  hlsl.replace(main_start, std::string::npos, code);
}

// Materials with a cube map. Looks for, in order:
//   rD.xyzw = cube(-rR, cubeMapData);             rR: away from the reflection
//   rC.xyz = tfetchCube(cube_map_sampler_..., ...).xyz;
// After that all of them do the same. With s for the shine texture's color:
//   result = lerp(lit, rC.xyz + highlight, max(s * 2 - 1, 0) * ext_material_params.x)
// and one multiplies that by another color, which leads to
//   oC0.xyz = rA.yzw * rB.xyz;
// Shows only what our reflection changes in that, to be added.
bool ReflectCubeMaterial(ReflectionStep step, std::string& hlsl) {
  const size_t main_start = hlsl.rfind("void main(");
  constexpr char kDirection[] = " = cube(-";
  const size_t cube = hlsl.find(kDirection, main_start);
  const size_t sample = hlsl.find(" = tfetchCube(cube_map_sampler_", cube);
  if (cube == std::string::npos || sample == std::string::npos) return false;
  const size_t name = cube + std::size(kDirection) - 1;
  const std::string away = hlsl.substr(name, hlsl.find(',', name) - name);
  const std::string color = AssignedAt(hlsl, sample);
  const std::string shine = ShineColor(hlsl, sample);
  if (shine.empty()) return false;
  static const std::regex kTinted(R"(oC0\.xyz = r\d+\.[xyzw]{3} \* (r\d+\.xyz);)");
  std::smatch tint;
  const bool tinted = std::regex_search(hlsl.cbegin() + sample, hlsl.cend(), tint, kTinted);
  const std::string show =
      "\toC0 = float4(max(" + shine + " * 2.0 - 1.0, 0.0) * ext_material_params.x * " +
      "(screenReflection.rgb - " + color + ") * screenReflection.a" +
      (tinted ? " * " + tint[1].str() : "") + ", FadeAmount.x);\n\treturn;\n";
  // On most pixels no reflection can be seen, so none is searched for there.
  const std::string where_seen =
      "if (any(" + shine + " * 2.0 - 1.0 > 0.002 / ext_material_params.x)) ";
  // From the bottom up, so that the positions found stay right.
  InsertAfterLine(hlsl, sample, show);
  InsertAfterLine(hlsl, cube,
                  GetReflection(step, where_seen, "FindReflection(iPos, -" + away + ".xyz)"));
  return DeclareInMain(hlsl, "\tfloat4 screenReflection = 0.0;\n");
}

// Riders have a picture for a round mirror instead, blue first. r5 is the
// surface's normal, r8.w how strongly it mirrors. Always added.
bool ReflectRider(ReflectionStep step, std::string& hlsl) {
  const size_t sample = hlsl.find("r11.xyz = tfetch2D(tex6_sampler_");
  const size_t mirrored = hlsl.find("r7.xyz = r8.www * r11.xyz;", sample);
  if (sample == std::string::npos || mirrored == std::string::npos) return false;
  InsertAfterLine(hlsl, mirrored, "\toC0 = float4(r7.zyx, AlphaFade.x);\n\treturn;\n");
  InsertAfterLine(hlsl, sample,
                  GetReflection(step, "", "FindReflectionOff(iPos, r5.xyz)") +
                      "\tr11.xyz = (screenReflection.bgr - r11.xyz) * screenReflection.a;\n");
  return DeclareInMain(hlsl, "\tfloat4 screenReflection = 0.0;\n");
}

// r6.ywz is the waves' normal until the shader reuses it; r1.w at the end is how
// much of the pixel dust covers.
bool ReflectWater(ReflectionStep step, std::string& hlsl) {
  std::string code = "\tfloat waterVisible = saturate(1.0 - r1.w);\n";
  const std::string search =
      "waterVisible < 0.01 ? NO_REFLECTION_SEARCHED : FindReflectionInWater(iPos, waterNormal)";
  if (step == ReflectionStep::kFind) {
    code += "\toC0 = " + search + ";\n\treturn;\n";
  } else {
    code += "\tfloat4 screenReflection = " +
            (step == ReflectionStep::kShowFound ? "FoundReflection(iPos)" : search) +
            ";\n\toC0.xyz = ReflectInWater(oC0.xyz, iPos, waterNormal, waterVisible, "
            "screenReflection);\n";
  }
  return InsertBefore(hlsl, "r0.x = dot(-r6.zyw, r7.zxy);", "\twaterNormal = r6.ywz;\n") &&
         InsertBefore(hlsl, "oC0.w = 1.0;", code) &&
         DeclareInMain(hlsl, "\tfloat3 waterNormal = 0.0;\n");
}

// The sea has a picture of the mirrored world (r5.xyz, shown 0.7 times as bright), except in
// races. Its own rules for how much shows stay. r15.xyz is the waves' normal, smoother far away.
bool ReflectSea(ReflectionStep step, std::string& hlsl) {
  const std::string show = step == ReflectionStep::kFind
                               ? ""
                               : "\tr5.xyz = lerp(r5.xyz, screenReflection.rgb / 0.7, "
                                 "screenReflection.a);\n";
  const size_t normal = hlsl.find("r15.xyz = r5.www * r15.xyz + r0.xyz;");
  if (normal == std::string::npos) return false;
  InsertAfterLine(hlsl, normal,
                  GetReflection(step, "", "FindReflectionInWater(iPos, r15.xyz)") + show);
  return DeclareInMain(hlsl, "\tfloat4 screenReflection = 0.0;\n");
}

}  // namespace

ReflectionKind ReflectionKindOf(uint64_t pixel_shader, const float* constants) {
  if (IsWater(pixel_shader)) return ReflectionKind::kWater;
  for (const Material& material : kMaterials) {
    if (material.shader != pixel_shader) continue;
    return constants[material.strength_register * 4] > kLeastStrength ? ReflectionKind::kSolid
                                                                      : ReflectionKind::kNone;
  }
  return ReflectionKind::kNone;
}

bool AddsReflections(uint64_t pixel_shader) {
  return !IsWater(pixel_shader);
}

uint32_t ReflectionSteps(Reflections choice) {
  return choice == Reflections::kGame ? 0 : kMostSteps / uint32_t(choice);
}

bool AddReflections(uint64_t shader, ReflectionStep step, std::string& hlsl) {
  std::string changed = hlsl;
  const bool adds = AddsReflections(shader);
  const bool found = shader == kWaterPixelShader   ? ReflectWater(step, changed)
                     : shader == kSeaPixelShader   ? ReflectSea(step, changed)
                     : shader == kRiderPixelShader ? ReflectRider(step, changed)
                                                   : ReflectCubeMaterial(step, changed);
  const std::string slots =
      "\n#define REFLECTION_COLOR_SLOT " + std::to_string(kReflectionColorSlot) +
      "\n#define REFLECTION_DEPTH_SLOT " + std::to_string(kReflectionDepthSlot) +
      "\n#define MOST_REFLECTION_STEPS " + std::to_string(kMostSteps) + ".0\n";
  if (!found) return false;
  if (adds || step == ReflectionStep::kFind) DropOwnResult(changed);
  if (!InsertFunctions(changed, slots + kSearchHlsl)) return false;
  hlsl = std::move(changed);
  return true;
}

}  // namespace moto::native

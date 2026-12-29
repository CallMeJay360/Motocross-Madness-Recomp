// Native renderer: motion vectors. See motion_vectors.h.

#include "native/motion_vectors.h"

#include <algorithm>
#include <cmath>
#include <regex>
#include <utility>

namespace moto::native {
namespace nrhi = rex::gpu::nrhi;
namespace {

// Matches the shaders' constant buffer.
struct Constants {
  float to_before[3][4];
  float size[2];
};

constexpr const char* kHlsl = R"(
cbuffer Constants : register(b0) {
  float4 g_ToBefore[3];  // from (screen x, y, stored depth, 1) to the x, y and w it had before
  float2 g_Size;         // of the image drawn to
};
Texture2D<float4> g_First : register(t0);   // the scene's depth, or the picture
Texture2D<float4> g_Motion : register(t1);
SamplerState g_Point : register(s0);
SamplerState g_Linear : register(s1);

void VsMain(uint id : SV_VertexID, out float4 position : SV_Position) {
  float2 uv = float2((id << 1) & 2, id & 2);
  position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

float4 CameraMain(float4 position : SV_Position) : SV_Target {
  float depth = g_First.Load(int3(position.xy, 0)).r;
  float2 screen = position.xy / g_Size * float2(2.0, -2.0) + float2(-1.0, 1.0);
  float4 now = float4(screen, depth, 1.0);
  float w = dot(g_ToBefore[2], now);
  if (w <= 0.0) return float4(0.0, 0.0, 0.0, depth);  // it was behind the camera
  float2 before = float2(dot(g_ToBefore[0], now), dot(g_ToBefore[1], now)) / w;
  return float4((before - screen) * float2(0.5, -0.5), 0.0, depth);
}

float4 ViewMain(float4 position : SV_Position) : SV_Target {
  static const float kFullColor = 40.0;  // pixels
  float2 uv = position.xy / g_Size;
  float3 picture = g_First.SampleLevel(g_Linear, uv, 0.0).rgb;
  float2 moved = -g_Motion.SampleLevel(g_Point, uv, 0.0).xy * g_Size;  // the way it went
  float strength = saturate(sqrt(length(moved) / kFullColor));
  float turn = atan2(moved.y, moved.x) / 6.2831853;
  float3 color = saturate(abs(frac(turn + float3(0.0, 2.0, 1.0) / 3.0) * 6.0 - 3.0) - 1.0);
  return float4(lerp(dot(picture, float3(0.3, 0.6, 0.1)) * 0.4, color, strength), 1.0);
}
)";

// 4x4, rows for column vectors. Double precision: positions in the world are large.
struct Matrix {
  double m[4][4];
};

Matrix ToMatrix(const float* rows) {
  Matrix result;
  for (int i = 0; i < 16; ++i) result.m[i / 4][i % 4] = rows[i];
  return result;
}

Matrix Multiply(const Matrix& a, const Matrix& b) {
  Matrix result = {};
  for (int r = 0; r < 4; ++r) {
    for (int c = 0; c < 4; ++c) {
      for (int i = 0; i < 4; ++i) result.m[r][c] += a.m[r][i] * b.m[i][c];
    }
  }
  return result;
}

// Gauss-Jordan elimination. False if there is no inverse.
bool Invert(Matrix a, Matrix& out) {
  out = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};
  for (int c = 0; c < 4; ++c) {
    int largest = c;
    for (int r = c + 1; r < 4; ++r) {
      if (std::abs(a.m[r][c]) > std::abs(a.m[largest][c])) largest = r;
    }
    if (!(std::abs(a.m[largest][c]) > 1e-12)) return false;
    std::swap(a.m[c], a.m[largest]);
    std::swap(out.m[c], out.m[largest]);
    const double scale = 1.0 / a.m[c][c];
    for (int i = 0; i < 4; ++i) a.m[c][i] *= scale, out.m[c][i] *= scale;
    for (int r = 0; r < 4; ++r) {
      if (r == c) continue;
      const double part = a.m[r][c];
      for (int i = 0; i < 4; ++i) a.m[r][i] -= part * a.m[c][i], out.m[r][i] -= part * out.m[c][i];
    }
  }
  return true;
}

// Replaces the only occurrence of a text. False if there isn't exactly one.
bool ReplaceOnly(std::string& text, const std::string& from, const std::string& to) {
  const size_t at = text.find(from);
  if (at == std::string::npos || text.find(from, at + 1) != std::string::npos) return false;
  text.replace(at, from.size(), to);
  return true;
}

// Every translated vertex shader has the same outputs, see kRectangleGsHlsl.
constexpr const char* kMovingMain = R"(
void main(in uint id : SV_VertexID, out float4 position : SV_Position,
          out float4 now : TEXCOORD0, out float4 before : TEXCOORD1)
{
  float4 u[21];  // the other outputs, not used
#define UNUSED_OUTPUTS u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[9], u[10], u[11], \
    u[12], u[13], u[14], u[15], u[16], u[17], u[18], u[19], u[20]
  Vertex(id, position, UNUSED_OUTPUTS);
  now = position;
  g_KeptStreamsOffset = g_EarlierStreams;
  Before_Vertex(id, before, UNUSED_OUTPUTS);
}
)";

}  // namespace

const char* const kMovingPixelShader = R"(
Texture2D<float4> g_Textures[20] : register(t0, space0);
float4 main(float4 position : SV_Position, float4 now : TEXCOORD0,
            float4 before : TEXCOORD1) : SV_Target {
  // Only where this surface is what the picture shows. Not left to the depth test:
  // a differently compiled shader may place it a rounding error off.
  static const float kTolerance = 0.002;  // of the distance from the camera
  float stored = g_Textures[14].Load(int3(position.xy, 0)).r;
  if (abs(position.z - stored) > stored * kTolerance || before.w <= 0.0) discard;
  return float4((before.xy / before.w - now.xy / now.w) * float2(0.5, -0.5), 1.0, position.z);
}
)";
static_assert(kMotionDepthSlot == 14);  // as in the shader above

bool AddEarlierPlace(std::string& hlsl) {
  const size_t main = hlsl.rfind("void main(");
  const size_t attribute = hlsl.rfind("#ifndef __spirv__\n[shader(", main);
  const size_t constants = hlsl.rfind("cbuffer VertexShaderConstants", main);
  const size_t constants_end = hlsl.find("};", constants);
  if (main == std::string::npos || attribute == std::string::npos ||
      constants == std::string::npos || constants_end > attribute) {
    return false;
  }
  std::string vertex = hlsl.substr(main);
  std::string buffer = hlsl.substr(constants, constants_end - constants) + "};\n";
  if (!ReplaceOnly(vertex, "void main(", "void Vertex(")) return false;

  // The same function again, using the earlier constants: a second buffer with
  // other names.
  std::string before = buffer + vertex;
  if (!ReplaceOnly(before, "register(b0, space4)", "register(b3, space4)")) return false;
  static const std::regex kConstant(R"(\bfloat4 (\w+)(\[\d+\])? : packoffset)");
  std::string names = "VertexShaderConstants|Vertex";
  for (std::sregex_iterator it(buffer.begin(), buffer.end(), kConstant), end; it != end; ++it) {
    names += "|" + (*it)[1].str();
  }
  before = std::regex_replace(before, std::regex("\\b(" + names + ")\\b"), "Before_$1");
  hlsl = hlsl.substr(0, attribute) + vertex + "\n" + before + kMovingMain;
  return true;
}

bool MotionPass::Init(nrhi::Device& device) {
  if (!pass_.Init(device, "motion_vectors", kHlsl, sizeof(Constants))) return false;
  camera_ = pass_.CreatePipeline(device, "CameraMain", kFormat);
  return camera_ != nullptr;
}

bool MotionPass::DrawCamera(nrhi::Device& device, nrhi::Cmd& cmd, nrhi::TextureView* depth,
                            uint32_t width, uint32_t height, const float* before,
                            const float* now, float min_depth, float max_depth) {
  Matrix from_screen;
  if (!camera_ || min_depth == max_depth || !Invert(ToMatrix(now), from_screen) ||
      !image_.Resize(device, width, height, kFormat)) {
    return false;
  }
  const Matrix to_before = Multiply(ToMatrix(before), from_screen);
  // The matrix wants z / w, of which the viewport stored
  // min_depth + z / w * (max_depth - min_depth). Put in here, in double
  // precision: far away z / w is 1 but for its last digits.
  const double range = double(max_depth) - min_depth;
  Constants constants{};
  constexpr int kRows[3] = {0, 1, 3};  // x, y, w
  for (int i = 0; i < 3; ++i) {
    const double* row = to_before.m[kRows[i]];
    constants.to_before[i][0] = float(row[0]);
    constants.to_before[i][1] = float(row[1]);
    constants.to_before[i][2] = float(row[2] / range);
    constants.to_before[i][3] = float(row[3] - row[2] * min_depth / range);
  }
  constants.size[0] = float(width);
  constants.size[1] = float(height);
  pass_.Draw(cmd, image_, camera_, {depth, depth, depth}, &constants);
  return true;
}

}  // namespace moto::native

// This code contains NVIDIA Confidential Information and is disclosed to you
// under a form of NVIDIA software license agreement provided separately to you.
//
// Notice
// NVIDIA Corporation and its licensors retain all intellectual property and
// proprietary rights in and to this software and related documentation and
// any modifications thereto. Any use, reproduction, disclosure, or
// distribution of this software and related documentation without an express
// license agreement from NVIDIA Corporation is strictly prohibited.
//
// ALL NVIDIA DESIGN SPECIFICATIONS, CODE ARE PROVIDED "AS IS.". NVIDIA MAKES
// NO WARRANTIES, EXPRESSED, IMPLIED, STATUTORY, OR OTHERWISE WITH RESPECT TO
// THE MATERIALS, AND EXPRESSLY DISCLAIMS ALL IMPLIED WARRANTIES OF NONINFRINGEMENT,
// MERCHANTABILITY, AND FITNESS FOR A PARTICULAR PURPOSE.
//
// Information and code furnished is believed to be accurate and reliable.
// However, NVIDIA Corporation assumes no responsibility for the consequences of use of such
// information or for any infringement of patents or other rights of third parties that may
// result from its use. No license is granted by implication or otherwise under any patent
// or patent rights of NVIDIA Corporation. Details are subject to change without notice.
// This code supersedes and replaces all information previously supplied.
// NVIDIA Corporation products are not authorized for use as critical
// components in life support devices or systems without express written approval of
// NVIDIA Corporation.
//
// Copyright (c) 2008-2021 NVIDIA Corporation. All rights reserved.
//
// Made available by NVIDIA under the Nvidia Source Code License (1-Way
// Commercial): thirdparty/HBAOPlus/LICENSE.txt. This file is a derivative work
// under the same license, adapted for the native renderer from
// thirdparty/HBAOPlus/shaders. Changes:
// - The 16 quarter-size layers are tiles of one image, read with Load, because
//   the render interface can't draw into texture arrays.
// - Options the game doesn't need are gone (second depth layer, normals from the
//   game, multisampling, sharpness profile), and so are the viewport offsets.
// - The blur reads occlusion and distance from two images instead of one.
// - High resolutions compute it at half the size; UpsampleAndApplyMain enlarges it.
// - The random turn of each layer is a table here instead of a constant.

// See hbao_plus.cpp for what each step does and how these are set.
cbuffer Constants : register(b0) {
  int2 g_Size;         // of the picture
  int2 g_QuarterSize;  // of one tile
  float2 g_UVToViewA;
  float2 g_UVToViewB;
  float g_LinearizeDepthA;
  float g_LinearizeDepthB;
  float g_RadiusToScreen;
  float g_NegInvR2;
  float g_NDotVBias;
  float g_AOAmount;
  float g_PowExponent;
  float g_ForegroundAORadiusPixels;
  float g_ViewDepthThresholdNegInv;
  float g_ViewDepthThresholdSharpness;
  float g_BlurSharpness;
  int g_Reduction;     // the scene is this many times larger than g_Size
  float2 g_BlurDelta;  // one pixel along the blur's direction, in UV
};
Texture2D<float> g_DepthTexture : register(t0);  // the game's, then meters
Texture2D<float3> g_NormalTexture : register(t1);
Texture2D<float> g_AOTexture : register(t2);
SamplerState g_PointClamp : register(s0);
SamplerState g_LinearClamp : register(s1);

static const float kPi = 3.14159265;
static const int kDirections = 8;
static const int kSteps = 4;
static const int kBlurRadius = 4;

struct Input {
  float4 pos : SV_Position;
  float2 uv : TEXCOORD0;
};

Input VsMain(uint id : SV_VertexID) {
  Input output;
  output.uv = float2((id << 1) & 2, id & 2);
  output.pos = float4(output.uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
  return output;
}

float3 UVToView(float2 uv, float view_depth) {
  return float3((g_UVToViewA * uv + g_UVToViewB) * view_depth, view_depth);
}

// --- Linearize depth ---

float Meters(float depth) { return 1.0 / (depth * g_LinearizeDepthA + g_LinearizeDepthB); }

float LinearizeMain(Input input) : SV_Target {
  return Meters(g_DepthTexture.Load(int3(int2(input.pos.xy) * g_Reduction, 0)));
}

// --- Reconstruct normals ---

float3 FetchViewPosition(int2 pixel) {
  float view_depth = g_DepthTexture.Load(int3(clamp(pixel, 0, g_Size - 1), 0));
  return UVToView((float2(pixel) + 0.5) / float2(g_Size), view_depth);
}

float3 MinDiff(float3 p, float3 after, float3 before) {
  float3 v1 = after - p;
  float3 v2 = p - before;
  return dot(v1, v1) < dot(v2, v2) ? v1 : v2;
}

float4 NormalMain(Input input) : SV_Target {
  int2 pixel = int2(input.pos.xy);
  float3 p = FetchViewPosition(pixel);
  float3 across = MinDiff(p, FetchViewPosition(pixel + int2(1, 0)),
                          FetchViewPosition(pixel - int2(1, 0)));
  float3 down = MinDiff(p, FetchViewPosition(pixel + int2(0, 1)),
                        FetchViewPosition(pixel - int2(0, 1)));
  return float4(normalize(cross(across, down)) * 0.5 + 0.5, 0.0);
}

// --- Deinterleave: tile (x, y) holds every 4th pixel, starting at (x, y) ---

float DeinterleaveMain(Input input) : SV_Target {
  int2 pixel = int2(input.pos.xy);
  int2 tile = pixel / g_QuarterSize;
  int2 source = (pixel - tile * g_QuarterSize) * 4 + tile;
  return g_DepthTexture.Load(int3(min(source, g_Size - 1), 0));
}

// --- Occlusion, on the tiles ---

struct AORadiusParams {
  float radius_pixels;
  float neg_inv_r2;
};

AORadiusParams GetAORadiusParams(float view_depth) {
  AORadiusParams params;
  params.radius_pixels = g_RadiusToScreen / view_depth;
  params.neg_inv_r2 = g_NegInvR2;
  float scale = min(1.0, g_ForegroundAORadiusPixels / params.radius_pixels);
  params.radius_pixels *= scale;
  params.neg_inv_r2 *= 1.0 / (scale * scale);
  return params;
}

float DepthThresholdFactor(float view_depth) {
  return saturate((view_depth * g_ViewDepthThresholdNegInv + 1.0) * g_ViewDepthThresholdSharpness);
}

// p, n: view-space position and normal at the center; s: position of a sample.
float ComputeAO(float3 p, float3 n, float3 s, AORadiusParams params) {
  float3 v = s - p;
  float v_dot_v = dot(v, v);
  float n_dot_v = dot(n, v) * rsqrt(v_dot_v);
  return saturate(n_dot_v - g_NDotVBias) * saturate(v_dot_v * params.neg_inv_r2 + 1.0);
}

float3 FetchTileViewPosition(int2 tile, int2 local) {
  local = clamp(local, 0, g_QuarterSize - 1);
  float view_depth = g_DepthTexture.Load(int3(tile * g_QuarterSize + local, 0));
  return UVToView((float2(local * 4 + tile) + 0.5) / float2(g_Size), view_depth);
}

float OccludeMain(Input input) : SV_Target {
  // Spreads the turns of neighbouring layers as evenly as possible.
  static const float kOrder[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
  int2 pixel = int2(input.pos.xy);
  int2 tile = pixel / g_QuarterSize;
  int2 local = pixel - tile * g_QuarterSize;
  float3 p = FetchTileViewPosition(tile, local);
  AORadiusParams params = GetAORadiusParams(p.z);
  float fade = DepthThresholdFactor(p.z);
  // Nothing to see when the radius covers less than a pixel.
  if (params.radius_pixels < 1.0 || fade <= 0.0) return 1.0;
  float3 n = g_NormalTexture.Load(int3(min(local * 4 + tile, g_Size - 1), 0)) * 2.0 - 1.0;

  // One step more than there are, so that the furthest samples still count.
  float step_pixels = params.radius_pixels / 4.0 / float(kSteps + 1);
  float order = kOrder[tile.y * 4 + tile.x];
  float ao = 0.0;
  [unroll] for (int i = 0; i < kDirections; ++i) {
    float angle = 2.0 * kPi / float(kDirections) * (float(i) + order / 16.0);
    float2 direction = float2(cos(angle), sin(angle));
    float ray_pixels = frac(order * 0.618034) * step_pixels + 1.0;
    [unroll] for (int j = 0; j < kSteps; ++j) {
      int2 there = local + int2(round(ray_pixels * direction));
      ao += ComputeAO(p, n, FetchTileViewPosition(tile, there), params);
      ray_pixels += step_pixels;
    }
  }
  ao *= g_AOAmount * fade / float(kDirections * kSteps);
  return saturate(1.0 - ao * 2.0);
}

// --- Reinterleave: the tiles back into one picture ---

float ReinterleaveMain(Input input) : SV_Target {
  int2 pixel = int2(input.pos.xy);
  return g_AOTexture.Load(int3((pixel & 3) * g_QuarterSize + (pixel >> 2), 0));
}

// --- Blur, across and then down ---

float CrossBilateralWeight(float r, float sample_depth, float depth_slope, float center_depth) {
  const float sigma = (float(kBlurRadius) + 1.0) * 0.5;
  const float falloff = 1.0 / (2.0 * sigma * sigma);
  float delta = (sample_depth - depth_slope * r - center_depth) * g_BlurSharpness;
  return exp2(-r * r * falloff - delta * delta);
}

void ProcessSample(float ao, float depth, float r, float depth_slope, float center_depth,
                   inout float total_ao, inout float total_weight) {
  float weight = CrossBilateralWeight(r, depth, depth_slope, center_depth);
  total_ao += weight * ao;
  total_weight += weight;
}

// One side. The first pixel gives the surface's slope, so that slanted ground
// counts as one surface.
void ProcessSide(float2 center, float2 delta, float center_depth, inout float total_ao,
                 inout float total_weight) {
  float2 uv = center + delta;
  float depth = g_DepthTexture.SampleLevel(g_PointClamp, uv, 0);
  float slope = depth - center_depth;
  ProcessSample(g_AOTexture.SampleLevel(g_PointClamp, uv, 0), depth, 1.0, slope, center_depth,
                total_ao, total_weight);
  uv = center + 2.0 * delta;
  ProcessSample(g_AOTexture.SampleLevel(g_PointClamp, uv, 0),
                g_DepthTexture.SampleLevel(g_PointClamp, uv, 0), 2.0, slope, center_depth, total_ao,
                total_weight);
  // The outer half reads two pixels at once.
  uv = center + 3.5 * delta;
  ProcessSample(g_AOTexture.SampleLevel(g_LinearClamp, uv, 0),
                g_DepthTexture.SampleLevel(g_LinearClamp, uv, 0), 3.0, slope, center_depth,
                total_ao, total_weight);
}

float ComputeBlur(float2 uv) {
  float center_depth = g_DepthTexture.SampleLevel(g_PointClamp, uv, 0);
  float total_ao = g_AOTexture.SampleLevel(g_PointClamp, uv, 0);
  float total_weight = 1.0;
  ProcessSide(uv, g_BlurDelta, center_depth, total_ao, total_weight);
  ProcessSide(uv, -g_BlurDelta, center_depth, total_ao, total_weight);
  return total_ao / total_weight;
}

float BlurMain(Input input) : SV_Target { return ComputeBlur(input.uv); }

// The second direction draws straight onto the picture, multiplying it.
float4 BlurAndApplyMain(Input input) : SV_Target {
  return float4(pow(saturate(ComputeBlur(input.uv)), g_PowExponent).xxx, 1.0);
}

// For half-size occlusion: enlarges it onto the picture instead, taking each pixel from
// the neighbours on its own surface. g_NormalTexture holds the scene's depth here.
float4 UpsampleAndApplyMain(Input input) : SV_Target {
  float away = Meters(g_NormalTexture.Load(int3(input.pos.xy, 0)).x);
  // Small pixels hold the depth of the scene's pixels 0, 2, 4...
  float2 place = (input.pos.xy - 0.5) / float(g_Reduction);
  int2 first = int2(floor(place));
  float2 part = place - float2(first);
  float total_ao = 0.0, total_weight = 0.0;
  [unroll] for (int i = 0; i < 4; ++i) {
    int2 corner = int2(i & 1, i >> 1);
    int3 pixel = int3(min(first + corner, g_Size - 1), 0);
    float2 share = lerp(1.0 - part, part, float2(corner));
    float depth = g_DepthTexture.Load(pixel);
    float same = saturate(1.0 - abs(away - depth) / (min(away, depth) * 0.04));
    // A trace of every neighbour keeps thin objects that match none defined.
    float weight = (share.x * share.y + 0.01) * (same + 0.001);
    total_ao += g_AOTexture.Load(pixel) * weight;
    total_weight += weight;
  }
  return float4(pow(saturate(total_ao / total_weight), g_PowExponent).xxx, 1.0);
}

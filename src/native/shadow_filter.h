// Native renderer: choice of sun shadow filters.
//
// The game smooths shadow edges in three ways: scenery compares 4 neighbouring
// shadow map texels with its own depth and blends the results, riders do the
// same one texel at a time, and the ground reads a blurred copy of the map.
// AddShadowFilter gives the translated shaders of all three our filters as
// well (ShadowFilter in graphics_settings.h). The choice reaches them as a
// constant (g_ShadowFilter), so it changes without new shaders.

#pragma once

#include <cstdint>
#include <string>

namespace moto::native {

// The ground. Its shader has neither the shadow map nor the matrix that leads
// into it, so ScenePass adds them: the map in this texture slot, the matrix
// (the first constants of the ground's vertex shader) as g_SunShadowMatrix.
constexpr uint64_t kGroundPixelShader = 0x15B561BF65E52093;
constexpr uint32_t kGroundShadowMapSlot = 15;

// g_ShadowFilter from this bit on: a number that turns every pixel's points differently.
// Another one for each picture lets TAA, FSR 3.1 and DLSS blend the dots away.
constexpr uint32_t kShadowNoiseShift = 8;

// Rewrites a translated pixel shader. Returns false, leaving it untouched, if
// it isn't one of the above (most shaders).
bool AddShadowFilter(uint64_t shader, std::string& hlsl);

}  // namespace moto::native

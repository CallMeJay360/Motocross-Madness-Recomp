// Native renderer: screen space reflections.
//
// The game's shiny materials blend in a picture of the surroundings made
// beforehand, by a strength per material and a shine texture. Here the same
// shaders look for the reflected point in the frame itself, and keep the game's
// picture where the screen doesn't show it. This is done for bikes, riders' reflective
// gear, the sea, and lakes and puddles, which have no reflections in the game. Everything
// else that shines (trucks, windows, ice, scenery) keeps the game's picture.
//
// Solid objects are drawn a second time once the world is complete. That only adds the
// difference to the game's picture, without their lighting and shadows. Water
// comes later in the frame and is drawn just once.
//
// At half or quarter resolution, an extra draw of an object finds its reflections
// for blocks of pixels, and the draw that shows them blends the nearest of those. So its
// textures, shadows and ripples stay sharp and no blocks can be seen.

#pragma once

#include <cstdint>
#include <string>

#include "native/graphics_settings.h"

namespace moto::native {

// Copies of the finished world for the shaders to search, in texture slots none
// of them use.
constexpr uint32_t kReflectionColorSlot = 13;
constexpr uint32_t kReflectionDepthSlot = 14;

// What a draw needs to reflect.
enum class ReflectionKind {
  kNone,
  kSolid,        // draw it again after the world
  kWater,        // drawn after the world anyway
};

// constants: the draw's pixel shader constants (4 floats per register), which
// hold the material's strength.
ReflectionKind ReflectionKindOf(uint64_t pixel_shader, const float* constants);

// How many points a ray checks on its way, at most.
uint32_t ReflectionSteps(Reflections choice);

// Whether the draw that shows a shader's reflections is to be added to the picture (alpha:
// how much the object has faded in) instead of replacing the object.
bool AddsReflections(uint64_t pixel_shader);

enum class ReflectionStep {
  kAll,        // find a reflection and show it
  kFind,       // only find it: the color, and in alpha how sure it is, -1 where not searched
  kShowFound,  // show those from an image of the picture's size, in the color's slot
};

// Adds the reflections to a translated pixel shader. False, leaving it untouched, if
// it isn't one of a shiny material.
bool AddReflections(uint64_t shader, ReflectionStep step, std::string& hlsl);

}  // namespace moto::native

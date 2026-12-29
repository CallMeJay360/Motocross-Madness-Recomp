// Native renderer: the resolution multiplier.
//
// 1x is the frame the game was made for (game_frame.h), wider or taller on
// screens that aren't 16:9 (aspect_ratio.h). The multiplier sizes
// the passes that cover the screen; the game's fixed-size ones (shadow maps,
// bloom, terrain patches) keep their size, as the effects are tuned to it.

#pragma once

#include <cstdint>

namespace moto::native {

// The chosen multiplier, 0.5 to 3. Any thread. Starts at what fills the window.
float ResolutionScale();
void SetResolutionScale(float scale);

// What is drawn, and what FSR 3.1 and DLSS enlarge that to: at least the window's size. They
// can't enlarge more than 3 times, so with them at least a third of that is drawn. Without
// them both are the multiplier.
float RenderScale();
float OutputScale();

// The same as the menu's choices: percent of the game's, or this one for the size at
// which the picture fills the window without being enlarged or shrunk.
constexpr int kAutoPercent = 0;
int ResolutionPercent();
void SetResolutionPercent(int percent);

// A 1x size in pixels at a multiplier.
uint32_t ScaledSize(uint32_t size, float scale);

}  // namespace moto::native

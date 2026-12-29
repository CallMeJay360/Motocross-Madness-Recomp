// Native renderer: what the rest of the game code calls.
//
// The native renderer draws parts of the frame itself with DirectX 12 instead
// of through Xbox 360 GPU emulation. Today that is the 2D layer (menus and
// HUD); see docs/native_renderer_plan.md.

#pragma once

#include <cstdint>

namespace moto::native {

// Which renderer shows is a setting: NativeRendering() in graphics_settings.h.

// The game finished a frame (its Direct3D swap).
void OnGuestFrameEnd();

// How much of the sea was in view lately, in pixels of the game's 1280x720. Any thread.
uint32_t VisibleSeaPixels();

}  // namespace moto::native

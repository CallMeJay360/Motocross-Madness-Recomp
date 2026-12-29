// The screen's aspect ratio.
//
// The game's 16:9 view is the least that is ever shown, never cropped: wider
// screens see more at the sides, taller ones more at the top and bottom. The
// 1x frame grows the same way, from 1280x720 to e.g. 1720x720 or 1280x800.
//
// Everything that depends on the shape asks here each frame (the camera, the
// HUD's area, the native renderer, the window's black bars), so it can change
// while the game runs.

#pragma once

#include <cstdint>

namespace moto {

// The 1x frame at the current aspect ratio, in pixels.
struct ScreenFrame {
  uint32_t width;
  uint32_t height;
  double Aspect() const { return double(width) / height; }
};

ScreenFrame CurrentScreenFrame();  // any thread

// Auto is the window's shape. Any thread. Starts at Auto.
enum class AspectRatio { k16x9, k16x10, k21x9, k32x9, kAuto };
AspectRatio CurrentAspectRatio();
void SetAspectRatio(AspectRatio ratio);

// "16:9", "Auto", ...
const char* AspectRatioName();

// The window's size in pixels, which Auto follows.
void SetWindowSize(uint32_t width, uint32_t height);
ScreenFrame WindowSize();

}  // namespace moto

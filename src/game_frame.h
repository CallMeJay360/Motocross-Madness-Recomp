// The frame the game was made for: every size and position it uses for the
// whole screen assumes 1280x720. Code that relates to that frame gets it from
// here, never from a number of its own.

#pragma once

#include <cstdint>

namespace moto {

inline constexpr uint32_t kGameFrameWidth = 1280;
inline constexpr uint32_t kGameFrameHeight = 720;
inline constexpr double kGameAspect = double(kGameFrameWidth) / kGameFrameHeight;

}  // namespace moto

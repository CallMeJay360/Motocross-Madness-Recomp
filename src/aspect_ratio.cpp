// The screen's aspect ratio. See aspect_ratio.h.

#include "aspect_ratio.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>

#include "game_frame.h"

namespace moto {
namespace {

struct Choice {
  const char* name;
  double aspect;  // 0: the window's
};

// Screens sold as 21:9 are a little wider (3440x1440 is 43:18), so there this one has thin
// black bars; Auto fills them.
constexpr Choice kChoices[] = {  // by AspectRatio
    {"16:9", kGameAspect}, {"16:10", 16.0 / 10}, {"21:9", 21.0 / 9},
    {"32:9", 32.0 / 9},    {"Auto", 0.0},
};
constexpr int kChoiceCount = int(std::size(kChoices));

// Windows of other shapes than these limits get black bars.
constexpr double kMinAspect = 4.0 / 3;
constexpr double kMaxAspect = 32.0 / 9;

std::atomic<int>& CurrentChoice() {
  static std::atomic<int> choice = int(AspectRatio::kAuto);
  return choice;
}

// Read together often enough that a frame with one old value does no harm.
std::atomic<uint32_t> g_window_width{kGameFrameWidth};
std::atomic<uint32_t> g_window_height{kGameFrameHeight};

// The nearest even number: passes at half the frame's size stay exact.
uint32_t RoundToEven(double size) { return uint32_t(std::lround(size / 2.0)) * 2; }

}  // namespace

ScreenFrame CurrentScreenFrame() {
  double aspect = kChoices[CurrentChoice().load(std::memory_order_relaxed)].aspect;
  if (aspect == 0.0) {
    aspect = std::clamp(WindowSize().Aspect(), kMinAspect, kMaxAspect);
  }
  if (aspect >= kGameAspect) return {RoundToEven(kGameFrameHeight * aspect), kGameFrameHeight};
  return {kGameFrameWidth, RoundToEven(kGameFrameWidth / aspect)};
}

AspectRatio CurrentAspectRatio() {
  return AspectRatio(CurrentChoice().load(std::memory_order_relaxed));
}

void SetAspectRatio(AspectRatio ratio) {
  CurrentChoice().store(int(ratio), std::memory_order_relaxed);
}

const char* AspectRatioName() {
  return kChoices[CurrentChoice().load(std::memory_order_relaxed)].name;
}

void SetWindowSize(uint32_t width, uint32_t height) {
  if (!width || !height) return;
  g_window_width.store(width, std::memory_order_relaxed);
  g_window_height.store(height, std::memory_order_relaxed);
}

ScreenFrame WindowSize() {
  return {g_window_width.load(std::memory_order_relaxed),
          g_window_height.load(std::memory_order_relaxed)};
}

}  // namespace moto

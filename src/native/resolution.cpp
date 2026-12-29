// Native renderer: the resolution multiplier. See resolution.h.

#include "native/resolution.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>

#include "aspect_ratio.h"
#include "native/graphics_settings.h"

namespace moto::native {
namespace {

constexpr float kScales[] = {0.5f, 2.0f / 3.0f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f, 3.0f};

float ClampScale(float scale) {
  return std::clamp(scale, std::begin(kScales)[0], std::end(kScales)[-1]);
}

constexpr float kAuto = 0.0f;  // stands for the scale that fills the window

std::atomic<float>& Scale() {
  static std::atomic<float> scale = kAuto;
  return scale;
}

float ScaleThatFillsWindow() {
  const ScreenFrame window = WindowSize();
  const ScreenFrame frame = CurrentScreenFrame();
  return ClampScale(std::min(float(window.width) / frame.width, float(window.height) / frame.height));
}

}  // namespace

float ResolutionScale() {
  const float scale = Scale().load(std::memory_order_relaxed);
  return scale == kAuto ? ScaleThatFillsWindow() : scale;
}

void SetResolutionScale(float scale) {
  Scale().store(ClampScale(scale), std::memory_order_relaxed);
}

float OutputScale() {
  const float scale = ResolutionScale();
  return UsesTemporalUpscaling() ? std::max(scale, ScaleThatFillsWindow()) : scale;
}

float RenderScale() {
  constexpr float kMostEnlarged = 3.0f;
  return std::max(ResolutionScale(), OutputScale() / kMostEnlarged);
}

int ResolutionPercent() {
  return int(std::lround(Scale().load(std::memory_order_relaxed) * 100.0f));
}

void SetResolutionPercent(int percent) {
  if (percent == kAutoPercent) {
    Scale().store(kAuto, std::memory_order_relaxed);
    return;
  }
  // 67% stands for two thirds.
  const float* scale = std::ranges::find_if(
      kScales, [&](float choice) { return std::lround(choice * 100.0f) == percent; });
  SetResolutionScale(scale != std::end(kScales) ? *scale : float(percent) / 100.0f);
}

uint32_t ScaledSize(uint32_t size, float scale) {
  return std::max(1u, uint32_t(std::lround(float(size) * scale)));
}

}  // namespace moto::native

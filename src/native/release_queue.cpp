#include "native/release_queue.h"

#include <cstdint>
#include <deque>
#include <variant>

namespace moto::native {
namespace {

namespace nrhi = rex::gpu::nrhi;

// A frame stays in use until the next one has been shown.
constexpr uint64_t kFramesHeld = 4;

struct Released {
  std::variant<nrhi::Buffer*, nrhi::Texture*, nrhi::TextureView*> resource;
  uint64_t frame;
};

std::deque<Released> g_released;  // oldest first
uint64_t g_frame = 0;

}  // namespace

void ReleaseLater(nrhi::Buffer* buffer) {
  if (buffer) g_released.push_back({buffer, g_frame});
}

void ReleaseLater(nrhi::Texture* texture) {
  if (texture) g_released.push_back({texture, g_frame});
}

void ReleaseLater(nrhi::TextureView* view) {
  if (view) g_released.push_back({view, g_frame});
}

void FreeReleased(nrhi::Device& device) {
  ++g_frame;
  while (!g_released.empty() && g_frame - g_released.front().frame > kFramesHeld) {
    std::visit([&](auto* resource) { device.DestroyDeferred(resource); },
               g_released.front().resource);
    g_released.pop_front();
  }
}

}  // namespace moto::native

#include "native/work_timer.h"

#include <rex/platform/perf.h>
#include <rex/logging/log_category.h>

namespace moto::native {

std::array<WorkTimer::Total, size_t(Work::kCount)> WorkTimer::totals_;

void WorkTimer::EndFrame() {
  const auto milliseconds = [](const Total& total) {
    return std::chrono::duration<double, std::milli>(total.time).count();
  };
  const auto& [shaders, pipelines, textures, texture_creation, buffers] = totals_;
  const double all = milliseconds(shaders) + milliseconds(pipelines) + milliseconds(textures) +
                     milliseconds(buffers);
  constexpr double kNoticeable = 5.0;
  if (all >= kNoticeable && rex::platform::IsGPUTimingRequested()) {
    REXLOG_INFO("New in this frame: {:.1f} ms ({} shaders {:.1f}, {} pipelines {:.1f}, "
                "{} textures {:.1f} of which creating {:.1f}, {} buffers {:.1f})",
                all, shaders.count, milliseconds(shaders), pipelines.count,
                milliseconds(pipelines), textures.count, milliseconds(textures),
                milliseconds(texture_creation), buffers.count, milliseconds(buffers));
  }
  totals_.fill({});
}

}  // namespace moto::native

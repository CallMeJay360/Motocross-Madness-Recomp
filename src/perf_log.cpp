// The performance log. See perf_log.h.

#include "perf_log.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <functional>
#include <string>
#include <vector>

#include <rex/gpu/native_output.h>
#include <rex/logging/log_category.h>
#include <rex/platform/perf.h>

namespace moto {

void UpdatePerfLog(rex::gpu::nrhi::Device& device) {
  if (!rex::platform::IsGPUTimingRequested()) return;
  static const auto gpu_time = rex::platform::FindCounter("gpu_busy_us");
  static const auto gpu_wait = rex::platform::FindCounter("gpu_wait_us");
  static const auto game_wait = rex::platform::FindCounter("cp_idle_us");
  // Microseconds since the last line.
  static int64_t gpu_total = 0, gpu_waited = 0, game_waited = 0;
  static uint32_t frames = 0;
  static auto since = std::chrono::steady_clock::now();

  const auto add = [](const auto& counter, int64_t& total) {
    if (counter) total += rex::platform::GetSnapshotCounter(*counter);
  };
  add(gpu_time, gpu_total);
  add(gpu_wait, gpu_waited);
  add(game_wait, game_waited);
  ++frames;
  const auto now = std::chrono::steady_clock::now();
  const double seconds = std::chrono::duration<double>(now - since).count();
  if (seconds < 1.0) return;

  const auto per_frame = [](double microseconds) { return microseconds / 1000.0 / frames; };
  const rex::gpu::PresentedFrames presented = rex::gpu::TakePresentedFrames();
  const double gpu_ms = per_frame(double(gpu_total));
  REXLOG_INFO(
      "Performance: {:.1f} frames a second ({:.1f} reached the window, {:.1f} to {:.1f} ms "
      "apart), GPU {:.2f} ms a frame; render thread waited {:.1f} ms for the GPU, {:.1f} for "
      "the game",
      frames / seconds, presented.count / seconds, presented.shortest_us / 1000.0,
      presented.longest_us / 1000.0, gpu_ms, per_frame(double(gpu_waited)),
      per_frame(double(game_waited)));

  std::vector<rex::gpu::nrhi::ProfileSpan> parts = device.TakeProfile();
  std::ranges::sort(parts, std::greater{}, &rex::gpu::nrhi::ProfileSpan::microseconds);
  std::string line;
  double native_ms = 0.0;
  for (const auto& part : parts) {
    line += std::format("{} {:.2f}, ", part.name, per_frame(part.microseconds));
    native_ms += per_frame(part.microseconds);
  }
  REXLOG_INFO("Performance:     {}the rest (emulated) {:.2f}", line, gpu_ms - native_ms);

  gpu_total = gpu_waited = game_waited = 0;
  frames = 0;
  since = now;
}

}  // namespace moto

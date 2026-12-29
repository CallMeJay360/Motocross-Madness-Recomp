// The game's own clock. See game_clock.h.

#include "game_clock.h"

#include <atomic>
#include <chrono>
#include <mutex>

#include "generated/default/motocross_funcs.h"

#include <rex/platform/perf.h>
#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>

#include "avatar/xe_compat.h"

namespace {

using rex::u32;

std::atomic<float> g_drawn_time = 0.0f;

}  // namespace

float moto::DrawnUpdateTime() { return g_drawn_time; }

// sub_82321988 updates the soma Timer each frame
// (r3 = timer). It measures real time and rounds the frame time to whole
// steps of "time_subdivision_" (8.32 ms): +392 raw frame ms (double),
// +376 frame_time ms, +436 num_steps, +412 glitch carry, +432 subdivision.
// Logs a one-second summary to see how the game's time reacts to frame rate.
REX_HOOK_RAW(sub_82321988) {
  const u32 timer = ctx.r3.u32;
  __imp__sub_82321988(ctx, base);
  static std::mutex mutex;
  static auto window_start = std::chrono::steady_clock::now();
  static u32 calls = 0, zero_steps = 0, steps_total = 0;
  static double frame_ms_total = 0.0, raw_ms_total = 0.0;
  std::lock_guard<std::mutex> lock(mutex);
  const float frame_ms = xe::load_and_swap<float>(xe::GuestPointer(timer + 376));
  static float newest = 0.0f;  // only this thread
  g_drawn_time = newest;
  newest = frame_ms;
  const u32 steps = xe::load_and_swap<u32>(xe::GuestPointer(timer + 436));
  const double raw_ms = xe::load_and_swap<double>(xe::GuestPointer(timer + 392));
  ++calls;
  frame_ms_total += frame_ms;
  raw_ms_total += raw_ms;
  steps_total += steps;
  if (frame_ms <= 0.0f) ++zero_steps;
  const auto now = std::chrono::steady_clock::now();
  if (std::chrono::duration<double>(now - window_start).count() >= 1.0) {
    if (rex::platform::IsGPUTimingRequested()) REXLOG_INFO("Game clock: timer {:08X} updates {} avg raw {:.2f} ms avg frame {:.2f} ms "
                "game ms/s {:.0f} steps {} zero-time frames {}",
                timer, calls, raw_ms_total / calls, frame_ms_total / calls, frame_ms_total,
                steps_total, zero_steps);
    calls = zero_steps = steps_total = 0;
    frame_ms_total = raw_ms_total = 0.0;
    window_start = now;
  }
}

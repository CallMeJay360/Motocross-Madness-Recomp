// Lets the processor rest while the game waits for the graphics card.
//
// The game's Direct3D waits in a loop that calls sub_8296C308 until the GPU has caught up.
// Each call only passes a moment with empty instructions. At the end of a frame that's most
// of the 33 ms, and kept a whole processor core busy: heat and battery for nothing, and less
// speed for the other cores. A short wait still goes like that, as it ends more exactly.

#include "generated/default/motocross_funcs.h"

#include <chrono>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <rex/ppc/hook.h>

namespace {

using Clock = std::chrono::steady_clock;

// Sleeps for about half a millisecond. Sleep() can't be that short.
void Rest() {
  static thread_local const HANDLE timer = CreateWaitableTimerExW(
      nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  LARGE_INTEGER due;
  due.QuadPart = -5000;  // from now, in 100 ns
  if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
    WaitForSingleObject(timer, INFINITE);
  }
}

}  // namespace

REX_HOOK_RAW(sub_8296C308) {
  // Calls that follow each other closely are of one wait.
  constexpr auto kSameWait = std::chrono::microseconds(50);
  constexpr auto kShortWait = std::chrono::microseconds(100);
  static thread_local Clock::time_point started, last;
  const Clock::time_point now = Clock::now();
  if (now - last > kSameWait) started = now;
  if (now - started > kShortWait) Rest();
  __imp__sub_8296C308(ctx, base);
  last = Clock::now();
}

// Skip intro: goes straight to the start screen instead of playing the logo video
// first. See skip_intro.h.
//
// The intro is a game state that checks every frame (sub_82FC8E88) whether its
// video has finished, and then goes to the start screen. Skipping marks the video
// as finished, so the game leaves the intro and frees the video as it always does.

#include "skip_intro.h"

#include "generated/default/motocross_funcs.h"

#include <atomic>
#include <cstdlib>

#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>

#include "avatar/xe_compat.h"

namespace {

using rex::u32;
using rex::u8;

// Intro state.
constexpr u32 kStepOffset = 68;  // 0 = waiting to start, 1 = playing
constexpr u32 kVideoOffset = 76;
constexpr u32 kStepPlaying = 1;
// Video player.
constexpr u32 kFinishedOffset = 48;  // byte

std::atomic<bool>& Skip() {
  static std::atomic<bool> skip = false;
  return skip;
}

}  // namespace

bool moto::SkipIntro() { return Skip().load(std::memory_order_relaxed); }

void moto::SetSkipIntro(bool skip) { Skip().store(skip, std::memory_order_relaxed); }

// The intro's update (r3: state).
REX_HOOK_RAW(sub_82FC8E88) {
  const u32 state = ctx.r3.u32;
  const u32 video = xe::load_and_swap<u32>(xe::GuestPointer(state + kVideoOffset));
  const u32 step = xe::load_and_swap<u32>(xe::GuestPointer(state + kStepOffset));
  if (moto::SkipIntro() && video && step == kStepPlaying) {
    u8* finished = xe::GuestPointer(video + kFinishedOffset);
    if (!*finished) REXLOG_INFO("Intro skipped");
    *finished = 1;
  }
  __imp__sub_82FC8E88(ctx, base);
}

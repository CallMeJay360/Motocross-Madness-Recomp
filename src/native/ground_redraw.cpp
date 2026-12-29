// When the game draws the nearby ground's textures: at its own pace at any frame rate, and
// all of them again when the native renderer asks.
//
// The game keeps them in slots (its TerrainTextureCache), one per piece of ground. Each
// frame it draws up to two: pieces that are new, or else ones in view that are marked as
// changed, which it does where tires left tracks. Made for 30 frames a second, so above that
// it's let draw only every 1/30 second; otherwise it does up to four times the work.
// Marking every slot and lifting the limit brings all of them up to date as soon as they're
// in view.

#include "native/ground_redraw.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <unordered_map>
#include <vector>

#include "generated/default/motocross_funcs.h"

#include <rex/ppc/hook.h>

#include "avatar/xe_compat.h"
#include "game_clock.h"

namespace moto::native {
namespace {

using rex::u32;
using rex::u8;

// TerrainTextureCache object.
constexpr u32 kEntriesBegin = 8, kEntriesEnd = 12;  // pointers to entries
constexpr u32 kEntrySlot = 4;
constexpr u32 kSlotChanged = 61;  // byte

std::atomic<bool> g_requested = false;

u32 Load(u32 address) { return xe::load_and_swap<u32>(xe::GuestPointer(address)); }
u8& Changed(u32 slot) { return *xe::GuestPointer(slot + kSlotChanged); }

std::vector<u32> MarkAll(u32 cache) {
  std::vector<u32> slots;
  const u32 end = Load(cache + kEntriesEnd);
  for (u32 entry = Load(cache + kEntriesBegin); entry != end; entry += sizeof(u32)) {
    slots.push_back(Load(Load(entry) + kEntrySlot));
    Changed(slots.back()) = 1;
  }
  return slots;
}

// Whether 1/30 second has passed since this cache last drew; always at 30 frames a second.
bool IsDue(u32 cache) {
  const float update_ms = moto::DrawnUpdateTime();
  if (update_ms <= 0.0f || update_ms > 30.0f) return true;
  using clock = std::chrono::steady_clock;
  constexpr auto kStep = std::chrono::duration_cast<clock::duration>(
      std::chrono::duration<double>(1.0 / 30.0));
  static std::unordered_map<u32, clock::time_point> next;
  const auto now = clock::now();
  clock::time_point& due = next[cache];
  // Half an update early still counts, so uneven updates don't lose turns.
  const auto slack = std::chrono::duration_cast<clock::duration>(
      std::chrono::duration<float, std::milli>(update_ms / 2.0f));
  if (now + slack < due) return false;
  due = std::max(due + kStep, now);
  return true;
}

}  // namespace

void RedrawGround() { g_requested = true; }

}  // namespace moto::native

// Draws ground textures (r3: cache, r4: how many at most). Calls itself for each next one.
REX_HOOK_RAW(sub_824EB700) {
  using namespace moto::native;
  static bool inside = false;
  static std::vector<u32> outdated;  // marked here and not drawn since
  static int frames_left = 0;        // slots that never come into view stay marked
  if (inside) {
    __imp__sub_824EB700(ctx, base);
    return;
  }
  if (g_requested.exchange(false)) {
    constexpr int kMostFrames = 60 * 30;  // a minute
    outdated = MarkAll(ctx.r3.u32);
    frames_left = kMostFrames;
  }
  std::erase_if(outdated, [](u32 slot) { return !Changed(slot); });
  if (!outdated.empty() && frames_left > 0) {
    --frames_left;
    ctx.r4.u64 = outdated.size();
  } else if (!IsDue(ctx.r3.u32)) {
    ctx.r4.u64 = 0;  // the game's own way of drawing none
  }
  inside = true;
  __imp__sub_824EB700(ctx, base);
  inside = false;
}

// The game builds a rider in an object of its own, from the local player's avatar, and
// can rebuild it (it does so to put riding gear on). These hooks keep track of the
// objects that show the player's avatar, and RefreshRider rebuilds them.
//
// The object: +88 length of a stored avatar (0: ask for one), +101 random rider, +102
// another source, +103 load in the background.

#include "avatar_refresh.h"

#include <mutex>
#include <set>

#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>

namespace {

using namespace moto::flash;

constexpr u32 kStoredLength = 88;
constexpr u32 kRandomRider = 101;
constexpr u32 kOtherSource = 102;
constexpr u32 kInBackground = 103;

std::mutex g_mutex;  // the game also loads riders on other threads
std::set<u32> g_riders;

u8 Byte(u32 address) { return *xe::GuestPointer(address); }

}  // namespace

// Loads a rider (r3: the object).
REX_HOOK_RAW(sub_82436DC0) {
  const u32 rider = ctx.r3.u32;
  if (!Load(rider + kStoredLength) && !Byte(rider + kRandomRider) && !Byte(rider + kOtherSource)) {
    std::lock_guard lock(g_mutex);
    g_riders.insert(rider);
  }
  __imp__sub_82436DC0(ctx, base);
}

// Destroys one (r3: the object).
REX_HOOK_RAW(sub_82435B18) {
  {
    std::lock_guard lock(g_mutex);
    g_riders.erase(ctx.r3.u32);
  }
  __imp__sub_82435B18(ctx, base);
}

void moto::RefreshRider(GameCalls& game) {
  std::set<u32> riders;
  {
    std::lock_guard lock(g_mutex);
    riders = g_riders;
  }
  REXLOG_INFO("Avatar: rebuilding {} rider(s)", riders.size());
  for (const u32 rider : riders) {
    game.Call(sub_82435600, rider);  // lets go of what it has
    game.Call(Byte(rider + kInBackground) ? sub_82436048 : sub_82436DC0, rider);
  }
}

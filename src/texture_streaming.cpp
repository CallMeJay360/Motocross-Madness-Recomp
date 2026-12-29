// Texture streaming: which of the game's textures are kept in memory at full size.
//
// A streamed texture (ManagedTexture2) has a 32x32 stand-in that is always there. Each draw
// reports how large its object is on screen (sub_824E28D8); above 0.05 the texture counts as used.
// One not used for 30 frames is freed and the stand-in is drawn (sub_824E2B30).
//
// The console needed the memory. Here objects are drawn farther away and in more detail, and the
// swaps showed (rails turned from red to white and gray), so whatever is drawn counts as used.
// Small objects report the lowest priority: when memory runs low, the game frees theirs first.

#include "generated/default/motocross_funcs.h"

#include <algorithm>

#include <rex/ppc/hook.h>

// A draw uses texture r3 on an object of size f1 on screen.
REX_HOOK_RAW(sub_824E28D8) {
  constexpr double kSmallestUsed = 0.051;  // just above the game's limit
  ctx.f1.f64 = std::max(ctx.f1.f64, kSmallestUsed);
  __imp__sub_824E28D8(ctx, base);
}

// The sea shows only where it can be seen.
//
// The game draws an invisible flat rectangle at sea level and asks the GPU how many of
// its pixels passed the depth test (its QueryXBox class; only the sea uses it). None: the
// sea isn't drawn. More than 2500: it also mirrors the world.
//
// The emulated GPU always answers 0: the game marks all results as unfinished before the
// test, which the SDK takes for the end of one. So the game gets the native renderer's
// count here, a picture or two old, and never waits for the GPU.

#include "generated/default/motocross_funcs.h"

#include <rex/ppc/hook.h>

#include "avatar/xe_compat.h"
#include "native/graphics_settings.h"
#include "native/native.h"

namespace {

constexpr rex::u32 kResult = 24;  // QueryXBox: the pixels counted

// For the emulated renderer, which can't count them: in view.
constexpr rex::u32 kAllPixels = 1280 * 720;

}  // namespace

// Start and end of the test: nothing left to do for the emulated GPU.
REX_HOOK_RAW(sub_82561EA8) {}
REX_HOOK_RAW(sub_82561EC0) {}

// Fetches the result (r3: the test).
REX_HOOK_RAW(sub_82561F08) {
  const rex::u32 pixels =
      moto::native::NativeRendering() ? moto::native::VisibleSeaPixels() : kAllPixels;
  xe::store_and_swap<rex::u32>(xe::GuestPointer(ctx.r3.u32 + kResult), pixels);
}

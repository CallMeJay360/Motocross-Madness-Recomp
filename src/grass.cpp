// Grass distance, and grass on or off.
//
// The grass is split into square cells. Every frame the game picks the ones in
// view (sub_82552580) and gives each an amount: 1 up to a start distance, then
// less and less until none is left at the end of the fade. The amount is the part
// of the cell's blades that is drawn. Cells are loaded once they come within reach
// and there is memory for them.
//
// Scaling both distances shows grass further away. With grass off, no cells are
// picked, so none are loaded or drawn.

#include "generated/default/motocross_funcs.h"

#include <rex/ppc/hook.h>

#include "avatar/xe_compat.h"
#include "native/graphics_settings.h"

namespace {

using rex::u32;

// Grass object.
constexpr u32 kFadeStart = 56, kFadeLength = 60;  // meters
constexpr u32 kPickedBegin = 84, kPickedEnd = 88;  // list of cell numbers

u32 Load(u32 address) { return xe::load_and_swap<u32>(xe::GuestPointer(address)); }
float LoadFloat(u32 address) { return xe::load_and_swap<float>(xe::GuestPointer(address)); }
void StoreFloat(u32 address, float value) {
  xe::store_and_swap<float>(xe::GuestPointer(address), value);
}

}  // namespace

// Picks the cells to draw (r3: grass, r4: camera).
REX_HOOK_RAW(sub_82552580) {
  const u32 grass = ctx.r3.u32;
  if (!moto::native::GrassEnabled()) {
    xe::store_and_swap<u32>(xe::GuestPointer(grass + kPickedEnd), Load(grass + kPickedBegin));
    return;
  }
  const float distance = moto::native::GrassDistanceScale();
  const float fade_start = LoadFloat(grass + kFadeStart);
  const float fade_length = LoadFloat(grass + kFadeLength);
  StoreFloat(grass + kFadeStart, fade_start * distance);
  StoreFloat(grass + kFadeLength, fade_length * distance);
  __imp__sub_82552580(ctx, base);
  StoreFloat(grass + kFadeStart, fade_start);
  StoreFloat(grass + kFadeLength, fade_length);
}

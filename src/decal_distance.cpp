// Terrain decal draw distance: how far away what lies on the ground is drawn.
//
// Roads, ice, snow, lakes and some of the sea are terrain decals: meshes laid over the terrain.
// The game draws none that is more than 300 m from the camera. They are kept in a tree of groups;
// each group knows the largest distance of what it holds, and every frame the game walks the
// tree for the decals in view.
//
// Water is drawn at any distance: from the mountain in Iceland, the sea appeared all at once.
// The others follow the prop distance setting.

#include "generated/default/motocross_funcs.h"

#include <rex/ppc/hook.h>

#include "avatar/xe_compat.h"
#include "native/graphics_settings.h"

namespace {

using rex::u32;

u32 Load(u32 address) { return xe::load_and_swap<u32>(xe::GuestPointer(address)); }

bool IsWater(u32 decal) {
  constexpr u32 kDecalData = 72, kDataEffect = 136;  // the game's list of effects at 8317A5F8
  constexpr u32 kWaterEffect = 4, kOpaqueWaterEffect = 17;
  const u32 effect = Load(Load(decal + kDecalData) + kDataEffect);
  return effect == kWaterEffect || effect == kOpaqueWaterEffect;
}

// The walks call themselves for the groups inside a group, passing the scale on.
thread_local bool t_walking = false;

void Walk(PPCContext& ctx, uint8_t* base, PPCFunc* walk) {
  const bool outermost = !t_walking;
  if (outermost) ctx.f1.f64 *= moto::native::PropDistanceScale();
  t_walking = true;
  walk(ctx, base);
  if (outermost) t_walking = false;
}

}  // namespace

// How far away a decal (r3) is drawn, in meters.
REX_HOOK_RAW(sub_823C3290) {
  constexpr double kAnyDistance = 10000.0;  // the maps are about 3 km wide
  const u32 decal = ctx.r3.u32;
  __imp__sub_823C3290(ctx, base);
  if (IsWater(decal)) ctx.f1.f64 = kAnyDistance;
}

// Finds the decals in view (r3: group, r4: camera, f1: scale of the distances).
REX_HOOK_RAW(sub_8237DBD0) { Walk(ctx, base, __imp__sub_8237DBD0); }

// The same walk, to load their textures.
REX_HOOK_RAW(sub_8237CFB0) { Walk(ctx, base, __imp__sub_8237CFB0); }

// Prop and crowd draw distance: how far away scenery and spectators are drawn.
//
// An object is a list of versions, from detailed to simple, each with the range
// of distances it is for. Past the last version's range nothing is drawn.
//
// Everything that never moves, spectators included, is kept in a tree of groups,
// which also stores how far away each group can be seen. Every frame the game
// walks it (sub_82500BA0) for the objects in view, and notes each one's distance
// divided by a view scale (which depends on the field of view). Those distances
// then pick the version to draw. A larger view scale makes objects count as
// closer, so they both appear further away and stay detailed for longer.
//
// Riders and other objects that move are found another way and keep the game's
// distances.

#include "generated/default/motocross_funcs.h"

#include <cstring>

#include <rex/ppc/hook.h>

#include "avatar/xe_compat.h"
#include "native/graphics_settings.h"

namespace {

using rex::u32;

u32 Load(u32 address) { return xe::load_and_swap<u32>(xe::GuestPointer(address)); }

// The walk calls itself for the groups inside a group, passing the scale on.
thread_local bool t_walking = false;

// Whether an object is a spectator: they all share one material, which
// sub_826F3C00 gives to their meshes.
bool IsSpectator(u32 object) {
  constexpr u32 kObjectClass = 0x82029534;  // an object with a list of versions
  constexpr u32 kSpectatorMaterial = 0x831FD67C;
  constexpr u32 kVersions = 12, kVersionModel = 12, kModelMeshes = 52, kMeshMaterial = 20;
  const u32 material = Load(kSpectatorMaterial);
  if (!material || Load(object) != kObjectClass) return false;
  const u32 versions = Load(object + kVersions);
  const u32 version = versions ? Load(versions) : 0;
  const u32 model = version ? Load(version + kVersionModel) : 0;
  const u32 meshes = model ? Load(model + kModelMeshes) : 0;
  const u32 mesh_handle = meshes ? Load(meshes) : 0;
  const u32 mesh = mesh_handle ? Load(mesh_handle) : 0;
  return mesh && Load(mesh + kMeshMaterial) == material;
}

// The walk's result: a guest std::vector of found objects.
constexpr u32 kListEnd = 4;    // in the vector
constexpr u32 kFoundSize = 12;  // object, farthest and nearest distance

// Drops the objects found since the list was `start` bytes long that are
// spectators, or those that aren't.
void Drop(u32 list, u32 start, bool spectators) {
  const u32 begin = Load(list);
  const u32 end = Load(list + kListEnd);
  u32 kept = begin + start;
  for (u32 found = kept; found < end; found += kFoundSize) {
    if (IsSpectator(Load(found)) == spectators) continue;
    if (kept != found) {
      std::memcpy(xe::GuestPointer(kept), xe::GuestPointer(found), kFoundSize);
    }
    kept += kFoundSize;
  }
  xe::store_and_swap<u32>(xe::GuestPointer(list + kListEnd), kept);
}

}  // namespace

// Finds the still objects in view (r3: group, r4: camera, r6: list to add to,
// f1: the view scale, squared).
REX_HOOK_RAW(sub_82500BA0) {
  if (t_walking) {
    __imp__sub_82500BA0(ctx, base);
    return;
  }
  const u32 list = ctx.r6.u32;
  const PPCContext start = ctx;
  auto walk = [&](double scale) {
    ctx = start;
    ctx.f1.f64 *= scale * scale;
    t_walking = true;
    __imp__sub_82500BA0(ctx, base);
    t_walking = false;
  };
  auto list_size = [&] { return Load(list + kListEnd) - Load(list); };

  const float props = moto::native::PropDistanceScale();
  const float crowd = moto::native::CrowdDistanceScale();
  const u32 before = list_size();
  walk(props);
  if (props == crowd) return;
  // Once more at the crowd's scale, keeping only the spectators from it.
  Drop(list, before, true);
  const u32 scenery = list_size();
  walk(crowd);
  Drop(list, scenery, false);
}

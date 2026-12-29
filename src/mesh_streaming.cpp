// Mesh streaming: scenery behind the camera stays loaded.
//
// The game frees a mesh's buffers once it hasn't been drawn for 60 frames, to
// fit the console's memory. Looking back after riding forward for a while then
// had to load everything again through a queue with several stages, so scenery
// popped in over about six frames.
//
// Unseen meshes are kept here for as long as there is plenty of free memory.
// When it runs low the game's own rule applies again.

#include "generated/default/motocross_funcs.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include <rex/platform/perf.h>
#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>

#include "avatar/xe_compat.h"

using rex::u32;

namespace {

// Mesh object.
constexpr u32 kMeshState = 148;
constexpr u32 kMeshUnseenFrames = 152;  // reset by drawing, negative = never freed
constexpr u32 kStateLoaded = 2;

constexpr int kUnseenLimit = 60;  // the game frees a mesh above this

// The game stops loading below about 5 MB; this leaves it ample room.
constexpr u32 kFreeMemoryNeeded = 64u << 20;
constexpr u32 kCheckInterval = 30;  // frames between free memory checks
constexpr u32 kLogInterval = 300;   // frames

// Only used by the thread that updates the scene.
bool g_keep = false;
u32 g_kept_meshes = 0;  // this frame

}  // namespace

// Once per frame: updates every loaded mesh and drops the freed ones.
REX_HOOK_RAW(sub_8242F6B0) {
  static u32 frame = 0;
  static u32 free_memory = 0;
  static u32 logged_meshes = 0;
  static u32 least_free = UINT32_MAX;  // since the last log line

  if (frame % kCheckInterval == 0) {
    PPCContext query = ctx;  // keeps this function's arguments intact
    __imp__sub_8241CB90(query, base);  // free memory in bytes
    free_memory = query.r3.u32;
    g_keep = free_memory >= kFreeMemoryNeeded;
    least_free = std::min(least_free, free_memory);
  }
  g_kept_meshes = 0;
  __imp__sub_8242F6B0(ctx, base);

  if (frame % kLogInterval == 0 && (g_kept_meshes != logged_meshes || least_free < kFreeMemoryNeeded)) {
    logged_meshes = g_kept_meshes;
    if (rex::platform::IsGPUTimingRequested()) REXLOG_INFO("Mesh streaming: {} unseen meshes kept loaded, {} MB free, at least {}",
                g_kept_meshes, free_memory >> 20, least_free >> 20);
    least_free = UINT32_MAX;
  }
  ++frame;
}

// Updates one mesh (r3): counts the frames it goes unseen and frees it above
// the limit. The count is held just below that.
REX_HOOK_RAW(sub_823B7EE8) {
  if (g_keep) {
    const u32 mesh = ctx.r3.u32;
    const auto unseen = static_cast<int>(
        xe::load_and_swap<u32>(xe::GuestPointer(mesh + kMeshUnseenFrames)));
    if (unseen >= kUnseenLimit &&
        xe::load_and_swap<u32>(xe::GuestPointer(mesh + kMeshState)) == kStateLoaded) {
      xe::store_and_swap<u32>(xe::GuestPointer(mesh + kMeshUnseenFrames), kUnseenLimit - 1);
      ++g_kept_meshes;
    }
  }
  __imp__sub_823B7EE8(ctx, base);
}

// Sun shadow map: covers the whole width of the screen, and reaches further
// ahead with the shadow distance setting.
//
// Every frame sub_823F4AC0(shadow, light direction, camera, light index)
// places a shadow camera ahead of the player's camera and queues a view that
// draws the casters it sees into a 1024x1024 depth map. A warp matrix gives
// the covered ground a trapezoid shape, narrow near the player and wide far
// away. Its sides open more slowly than the screen does, so distant ground and
// tall scenery near the screen's edge lay outside the map: shadows on the
// pyramid broke off along a line that moved as the camera turned.
//
// The warp matrix is widened here just enough to reach both screen edges, each
// side on its own, so sharpness is only spent where it is needed. The game
// derives drawing, sampling and caster culling from that one matrix.
//
// How far ahead the map reaches depends on the camera: about 165-185 m while
// riding, 112 m in the main menu, 7-12 m in close-ups of riders. The warp
// squeezes distant ground so much that the map's edge only has to move a little
// to reach much further: from riding, 400 m costs about 5% of the sharpness
// nearby. Close-ups would lose over half, so they keep the game's distance.

#include "generated/default/motocross_funcs.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>

#include "aspect_ratio.h"
#include "avatar/xe_compat.h"
#include "game_frame.h"
#include "native/graphics_settings.h"
#include "native/native.h"
#include "native/scene_capture.h"

using rex::u32;
using rex::u8;

namespace {

using Vector = std::array<float, 4>;
using Matrix = std::array<Vector, 4>;  // row vectors: v * matrix

// Camera object: camera-to-world matrix (right, up, back, position), then the
// projection.
constexpr u32 kCameraWorld = 144;
constexpr u32 kCameraProjection = 208;
constexpr u32 kCameraAspect = 284;

// The camera sub_823F4AC0 is fitting the shadow to, while it runs.
thread_local u32 t_camera = 0;

float LoadFloat(u32 address) { return xe::load_and_swap<float>(xe::GuestPointer(address)); }

Matrix LoadMatrix(u32 address) {
  Matrix m;
  for (u32 i = 0; i < 16; ++i) m[i / 4][i % 4] = LoadFloat(address + i * 4);
  return m;
}

Vector Transform(const Vector& v, const Matrix& m) {
  Vector out{};
  for (int i = 0; i < 4; ++i) {
    for (int j = 0; j < 4; ++j) out[j] += v[i] * m[i][j];
  }
  return out;
}

// A range of the shadow map in one direction, where -1..1 is what the game
// covers.
struct Range {
  float low = -1.0f;
  float high = 1.0f;
};

// The range that also holds what the screen's edges show: points along its four
// corners, kept between the foot of a slope and the top of the tallest scenery. Height
// matters because the light comes in at an angle: the pyramid's upper steps
// lie much further sideways in the map than the ground below them.
Range ScreenRange(u32 camera, const Matrix& view, const Matrix& projection, const Matrix& warp) {
  constexpr float kDistances[] = {3, 6, 12, 25, 50, 100, 200};  // meters
  constexpr float kLowest = -30.0f;  // meters from the camera's height
  constexpr float kTallest = 60.0f;
  constexpr float kPadding = 1.05f;  // "slightly off screen"
  constexpr float kLimit = 4.0f;     // keeps some sharpness at steep angles

  Range range;
  const Matrix world = LoadMatrix(camera + kCameraWorld);
  const Vector &right = world[0], &up = world[1], &back = world[2], &eye = world[3];
  const float half_width = 1.0f / LoadFloat(camera + kCameraProjection);
  const float half_height = 1.0f / LoadFloat(camera + kCameraProjection + 5 * 4);
  for (const float x : {-half_width, half_width}) {
    for (const float y : {-half_height, half_height}) {
      Vector ray;
      for (int i = 0; i < 3; ++i) ray[i] = -back[i] + x * right[i] + y * up[i];
      for (const float distance : kDistances) {
        const float height = std::clamp(ray[1] * distance, kLowest, kTallest);
        const Vector point = {eye[0] + ray[0] * distance, eye[1] + height,
                              eye[2] + ray[2] * distance, 1.0f};
        const Vector clip = Transform(Transform(Transform(point, view), projection), warp);
        if (clip[3] <= 0.0f) continue;  // behind the trapezoid's narrow end
        const float sideways = clip[1] / clip[3] * kPadding;
        range.low = std::min(range.low, sideways);
        range.high = std::max(range.high, sideways);
      }
    }
  }
  range.low = std::max(range.low, -kLimit);
  range.high = std::min(range.high, kLimit);
  return range;
}

// The range ahead of the player (towards -1) that reaches this many meters, or
// the game's own in close-ups.
Range DistanceRange(float meters, u32 camera, const Matrix& view, const Matrix& projection,
                    const Matrix& warp) {
  Range range;
  const Matrix world = LoadMatrix(camera + kCameraWorld);
  const Vector &back = world[2], &eye = world[3];
  const float length = std::hypot(back[0], back[2]);
  if (length < 0.01f) return range;  // looking straight up or down
  const Vector point = {eye[0] - back[0] / length * meters, eye[1],
                        eye[2] - back[2] / length * meters, 1.0f};
  const Vector clip = Transform(Transform(Transform(point, view), projection), warp);
  constexpr float kCloseUp = -1.5f;  // no other camera comes near this
  const float ahead = clip[3] > 0.0f ? clip[0] / clip[3] : 0.0f;
  if (ahead > kCloseUp) range.low = std::min(range.low, ahead);
  return range;
}

// Changes the warp so that range fills the map in one direction (axis 0:
// ahead, 1: sideways): value' = value * scale + w * offset.
void FitWarp(Matrix& warp, int axis, const Range& range) {
  const float scale = 2.0f / (range.high - range.low);
  const float offset = -(range.high + range.low) / (range.high - range.low);
  for (Vector& row : warp) row[axis] = row[axis] * scale + row[3] * offset;
}

}  // namespace

// Gives the camera a newly chosen aspect ratio. Normally the game's view
// manager does (see "Aspect ratio fix" in motocross_hooks.cpp), but it stops
// while the game is paused, and the picture was stretched until it resumed.
// The shadow is still placed every frame then.
void UpdateCameraShape(PPCContext& ctx, u8* base, u32 camera) {
  const float aspect = float(moto::CurrentScreenFrame().Aspect());
  if (std::abs(LoadFloat(camera + kCameraAspect) - aspect) < 0.001f) return;
  PPCContext call = ctx;  // keeps this function's arguments intact
  call.r3.u64 = camera;
  call.f1.f64 = moto::kGameAspect;  // the hook there turns it into the chosen one
  sub_823D01C8(call, base);
}

REX_HOOK_RAW(sub_823F4AC0) {
  UpdateCameraShape(ctx, base, ctx.r5.u32);
  // The native renderer's ambient occlusion and reflections need the camera.
  moto::native::SceneCamera camera;
  for (u32 i = 0; i < 16; ++i) {
    camera.world[i] = LoadFloat(ctx.r5.u32 + kCameraWorld + i * 4);
    camera.projection[i] = LoadFloat(ctx.r5.u32 + kCameraProjection + i * 4);
  }
  moto::native::NoteSceneCamera(camera);
  t_camera = ctx.r5.u32;
  __imp__sub_823F4AC0(ctx, base);
  t_camera = 0;
}

// Builds the sampling matrix (r3) from the shadow camera's view (r5),
// projection (r6) and warp (r7). The caller then builds the drawing matrix
// from the same projection and warp, so changing the warp here fits both.
REX_HOOK_RAW(sub_823F3398) {
  if (t_camera) {
    const u32 warp_address = ctx.r7.u32;
    const Matrix view = LoadMatrix(ctx.r5.u32), projection = LoadMatrix(ctx.r6.u32);
    Matrix warp = LoadMatrix(warp_address);
    const float meters = moto::native::ShadowDistance();
    const Range ahead =
        meters > 0.0f ? DistanceRange(meters, t_camera, view, projection, warp) : Range();
    const Range sideways =
        ScreenRange(t_camera, view, projection, warp);
    FitWarp(warp, 0, ahead);
    FitWarp(warp, 1, sideways);
    for (u32 i = 0; i < 16; ++i) {
      xe::store_and_swap<float>(xe::GuestPointer(warp_address + i * 4), warp[i / 4][i % 4]);
    }
  }
  __imp__sub_823F3398(ctx, base);
}

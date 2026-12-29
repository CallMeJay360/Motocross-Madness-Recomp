// Native renderer: 2D capture. See ui_capture.h.

#include "native/ui_capture.h"

#include "generated/default/motocross_funcs.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cstdlib>
#include <mutex>
#include <unordered_set>
#include <utility>

#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>

#include "avatar/xe_compat.h"
#include "game_frame.h"
#include "hud_layout.h"
#include "native/gpu_state.h"
#include "native/native.h"
#include "native/resolve_bridge.h"
#include "native/scene_capture.h"
#include "native/ui_pass.h"
#include "native/ui_textures.h"

using rex::u32;

namespace moto::native {
namespace {

// Scaleform's Xbox 360 renderer (docs/d3d_map.md). Draws called from here are
// the 2D layer.
constexpr u32 kScaleformRendererBegin = 0x82463610;
constexpr u32 kScaleformRendererEnd = 0x8246A278;

// Device fields (docs/d3d_map.md).
constexpr u32 kDeviceVertexConstants = 1920;  // float4[], big-endian
constexpr u32 kDevicePixelConstants = 6016;   // float4[], big-endian
constexpr u32 kDeviceBlendControl = 12280;
constexpr u32 kDeviceBlendFlags = 12284;  // top bit: alpha blend enable
constexpr u32 kDeviceFetchConstants = 1152;  // GPU texture fetch constants, 24 bytes per stage
constexpr u32 kDeviceStageTextures = 12920;  // bound texture object per stage
constexpr u32 kDeviceViewport = 13024;      // float x, y, width, height
constexpr u32 kDeviceColorTarget = 12816;   // bound color surface object
constexpr u32 kDevicePixelShader = 13068;
constexpr u32 kDeviceVertexShader = 13072;

constexpr u32 kDeviceColorMask = 12292;       // render target 0 write mask, RGBA bits
constexpr u32 kDeviceDepthControl = 10548;    // RB_DEPTHCONTROL
constexpr u32 kDeviceStencilRefMask = 10496;  // RB_STENCILREFMASK

// Scaleform's renderer object holds a table of pixel shaders, starting with
// number 1. Its number says what a shader does (docs/d3d_map.md).
constexpr u32 kRendererPixelShaders = 112;

// A render target surface object: low 14 bits of +24 are its width, of +28
// its height (docs/d3d_map.md).
constexpr u32 kSurfaceWidthOffset = 24;

// A texture object's GPU fetch constant follows its 0x1C-byte resource header.
constexpr u32 kTextureFetchConstantOffset = 0x1C;

constexpr u32 kPrimitiveTriangleList = 4;
constexpr u32 kIndexFormat16 = 1;

// Vertex sizes. Text and images: float4 position, float2 uv, color. Shapes:
// 16-bit x and y, then a color, then edge factors.
constexpr u32 kImageVertexStride = 28;
constexpr u32 kShapeStride = 4;
constexpr u32 kShapeColorStride = 8;
constexpr u32 kShapeFactorsStride = 12;

constexpr uint32_t kFactorsTexture = 0xFFFFFFFF;  // all texture, no edge fade
constexpr uint32_t kFactorsColor = 0xFF000000;    // all vertex color, no edge fade
constexpr uint32_t kFactorsEdgeMask = 0xFF000000;

u32 Load32(u32 address) { return xe::load_and_swap<u32>(xe::GuestPointer(address)); }
float LoadFloat(u32 address) { return xe::load_and_swap<float>(xe::GuestPointer(address)); }

void LoadFloat4(u32 address, float out[4]) {
  for (int i = 0; i < 4; ++i) out[i] = LoadFloat(address + i * 4);
}

void LoadFetchConstant(u32 texture, uint32_t out[6]) {
  for (int i = 0; i < 6; ++i) out[i] = Load32(texture + kTextureFetchConstantOffset + i * 4);
}

uint32_t FetchBaseAddress(const uint32_t fetch[6]) { return fetch[1] & 0xFFFFF000u; }

struct UiShaderInfo {
  UiShader shader = UiShader::kShape;
  bool textured = false;
  bool two_textures = false;  // the second one in place of the vertex color
  bool multiply = false;
  bool solid = false;  // one color for the whole shape, in pixel constant c0
};

// Scaleform's pixel shaders by number. Those left out belong to video and
// filters, which haven't been needed yet.
bool ShaderInfoFor(u32 number, UiShaderInfo& out) {
  switch (number) {
    case 1: out = {.solid = true}; return true;
    case 2:
    case 5: out = {.textured = true}; return true;
    case 3:
    case 6: out = {.textured = true, .multiply = true}; return true;
    case 4: out = {.shader = UiShader::kText, .textured = true}; return true;
    case 11:
    case 12: out = {}; return true;
    case 13: out = {.textured = true}; return true;
    case 14: out = {.textured = true, .two_textures = true}; return true;
    case 15:
    case 16: out = {.multiply = true}; return true;
    case 17: out = {.textured = true, .multiply = true}; return true;
    case 18: out = {.textured = true, .two_textures = true, .multiply = true}; return true;
    default: return false;
  }
}

// The pixel shader this thread's Scaleform code selected last.
thread_local u32 t_shader_number = 0;
thread_local u32 t_shader_object = 0;

// Text and image colors are ARGB; the native pass takes RGBA bytes. Shape
// colors and edge factors already are: Scaleform's text vertex shader swaps
// red and blue, its shape ones don't.
uint32_t ArgbToRgba(u32 argb) {
  return ((argb >> 16) & 0xFF) | (argb & 0xFF00) | ((argb & 0xFF) << 16) | (argb & 0xFF000000u);
}

// True when the bound render target is the screen. Narrower ones are
// Scaleform's off-screen images (menu transitions), which stay emulated.
// Checks the color target: loading screens draw without a depth surface.
bool IsScreenTarget(u32 device) {
  const u32 surface = Load32(device + kDeviceColorTarget);
  return surface && (Load32(surface + kSurfaceWidthOffset) & 0x3FFF) == kGameFrameWidth;
}

// The vertices of one draw call, in guest memory.
struct UiGeometry {
  u32 primitive = 0;
  u32 count = 0;  // vertices drawn: the index count when there are indices
  u32 vertices = 0;
  u32 stride = 0;
  u32 indices = 0;  // 0: none
  bool index_16bit = true;
};

struct Capture {
  std::atomic<bool> pass_active{false};
  std::atomic<bool> over_native_scene{false};

  // The HUD is drawn on another thread than the one that ends the frame.
  std::mutex building_mutex;  // guards the members up to pending_stencil_value
  UiFrame building;
  // Native and emulated 2D can't interleave: the native pass draws after the
  // whole emulated frame. So each frame is all native or all emulated, decided
  // by whether the previous frame had a 2D draw we can't capture yet. Over the
  // native 3D scene the emulated 2D is hidden, so there it's always native.
  bool frame_native = false;
  bool needs_emulation = false;
  bool pending_stencil_clear = false;  // for the next captured draw
  uint8_t pending_stencil_value = 0;

  // Guest addresses written by Resolve: screen copies, which live on the
  // emulated GPU and are not in guest memory. Draws sampling them stay emulated.
  std::mutex resolve_mutex;
  std::unordered_set<uint32_t> resolve_targets;

  std::mutex finished_mutex;
  UiFrame finished;
  bool has_finished = false;

  bool IsResolveTarget(uint32_t address) {
    std::lock_guard<std::mutex> lock(resolve_mutex);
    return resolve_targets.count(address) != 0;
  }

  // Returns true when the native 2D pass draws this instead of the emulated GPU.
  bool Take(u32 device, const UiGeometry& geometry) {
    if (!IsScreenTarget(device)) {  // render-to-texture stays emulated
      return false;
    }
    std::lock_guard<std::mutex> lock(building_mutex);
    if (!Add(device, geometry)) {
      needs_emulation = true;
      return false;
    }
    return frame_native && pass_active.load();
  }

  // Whether the native pass can draw a stage's texture: one it can load that isn't a
  // copy of the screen.
  bool CanDraw(u32 device, u32 stage, const uint32_t fetch[6]) {
    return Load32(device + kDeviceStageTextures + stage * 4) && IsUiTextureSupported(fetch) &&
           !IsCubeTexture(fetch) && !IsVolumeTexture(fetch) &&
           !IsResolveTarget(FetchBaseAddress(fetch));
  }

  // Called with building_mutex held. Adds the draw to the frame list.
  bool Add(u32 device, const UiGeometry& geometry) {
    UiDraw draw;
    // Stage 0 exactly as the GPU will see it (SetTexture merges the sampler
    // settings into this copy).
    for (int i = 0; i < 6; ++i) {
      draw.texture_fetch[i] = Load32(device + kDeviceFetchConstants + i * 4);
    }
    const bool shape = geometry.stride == kShapeStride || geometry.stride == kShapeColorStride ||
                       geometry.stride == kShapeFactorsStride;
    if (geometry.primitive != kPrimitiveTriangleList || geometry.count == 0 ||
        (!shape && geometry.stride != kImageVertexStride)) {
      return false;
    }
    const u32 pixel_shader = Load32(device + kDevicePixelShader);
    UiShaderInfo info;
    if (pixel_shader != t_shader_object || !ShaderInfoFor(t_shader_number, info)) {
      return false;
    }
    if (info.textured) {
      if (!CanDraw(device, 0, draw.texture_fetch)) {
        return false;
      }
    }
    if (info.two_textures) {
      for (int i = 0; i < 6; ++i) {
        draw.second_texture_fetch[i] = Load32(device + kDeviceFetchConstants + (6 + i) * 4);
      }
      if (!CanDraw(device, 1, draw.second_texture_fetch)) {
        return false;
      }
    }

    draw.shader = info.shader;
    draw.textured = info.textured;
    draw.two_textures = info.two_textures;
    draw.multiply = info.multiply;
    draw.blend_control = Load32(device + kDeviceBlendControl);
    draw.blend_enable = (Load32(device + kDeviceBlendFlags) & 0x80000000u) != 0;
    draw.color_mask = Load32(device + kDeviceColorMask) & 0xF;
    const u32 depth_control = Load32(device + kDeviceDepthControl);
    if (depth_control & kStencilEnable) {
      draw.depth_control = depth_control & kStencilBits;
      draw.stencil_ref_mask = Load32(device + kDeviceStencilRefMask);
    }
    draw.clear_stencil = std::exchange(pending_stencil_clear, false);
    draw.clear_stencil_value = pending_stencil_value;
    for (int row = 0; row < 4; ++row) {
      LoadFloat4(device + kDeviceVertexConstants + row * 16, draw.position_rows[row]);
    }
    if (info.solid) {
      LoadFloat4(device + kDevicePixelConstants, draw.color_add);  // color_mul stays 0
    } else {
      LoadFloat4(device + kDevicePixelConstants + 2 * 16, draw.color_mul);
      LoadFloat4(device + kDevicePixelConstants + 3 * 16, draw.color_add);
    }
    // The alpha is scaled before the shader's last step, so every blend mode fades.
    const float opacity = CurrentHudClipOpacity();
    draw.color_mul[3] *= opacity;
    draw.color_add[3] *= opacity;
    draw.viewport = {LoadFloat(device + kDeviceViewport), LoadFloat(device + kDeviceViewport + 4),
                     LoadFloat(device + kDeviceViewport + 8),
                     LoadFloat(device + kDeviceViewport + 12)};
    // The viewport is the centered 16:9 area (motocross_hooks.cpp). Moving it
    // (Fit to Screen) moves the draw without changing its shape.
    if (CurrentHudClipFillsScreen()) {
      draw.viewport = {0.0f, 0.0f, float(kGameFrameWidth), float(kGameFrameHeight)};
    } else {
      const HudOffset offset = CurrentHudOffset();
      draw.viewport.x += offset.x * (kGameFrameWidth - draw.viewport.width) / 2;
      draw.viewport.y += offset.y * (kGameFrameHeight - draw.viewport.height) / 2;
    }
    draw.first_vertex = static_cast<uint32_t>(building.vertices.size());
    draw.vertex_count = geometry.count;
    if (shape) {
      AddShapeVertices(device, geometry, info);
    } else {
      AddImageVertices(geometry);
    }
    building.draws.push_back(draw);
    return true;
  }

  static u32 VertexAddress(const UiGeometry& geometry, u32 i) {
    u32 index = i;
    if (geometry.indices) {
      index = geometry.index_16bit
                  ? xe::load_and_swap<uint16_t>(xe::GuestPointer(geometry.indices + i * 2))
                  : Load32(geometry.indices + i * 4);
    }
    return geometry.vertices + index * geometry.stride;
  }

  void AddImageVertices(const UiGeometry& geometry) {
    for (u32 i = 0; i < geometry.count; ++i) {
      const u32 v = VertexAddress(geometry, i);
      UiVertex& out = building.vertices.emplace_back();
      LoadFloat4(v, out.position);
      out.uv[0] = LoadFloat(v + 16);
      out.uv[1] = LoadFloat(v + 20);
      out.color = ArgbToRgba(Load32(v + 24));
      out.factors = kFactorsTexture;
    }
  }

  // Shapes get their texture coordinates from the position, through vertex
  // shader constants c4 and c5, and c6 and c7 for a second texture.
  void AddShapeVertices(u32 device, const UiGeometry& geometry, const UiShaderInfo& info) {
    float uv_rows[4][4];
    for (int row = 0; row < 4; ++row) {
      LoadFloat4(device + kDeviceVertexConstants + (4 + row) * 16, uv_rows[row]);
    }
    for (u32 i = 0; i < geometry.count; ++i) {
      const u32 v = VertexAddress(geometry, i);
      const float x = xe::load_and_swap<int16_t>(xe::GuestPointer(v));
      const float y = xe::load_and_swap<int16_t>(xe::GuestPointer(v + 2));
      UiVertex& out = building.vertices.emplace_back();
      out.position[0] = x;
      out.position[1] = y;
      out.position[2] = 0.0f;
      out.position[3] = 1.0f;
      for (int c = 0; c < 2; ++c) {
        out.uv[c] = uv_rows[c][0] * x + uv_rows[c][1] * y + uv_rows[c][3];
        out.second_uv[c] = uv_rows[2 + c][0] * x + uv_rows[2 + c][1] * y + uv_rows[2 + c][3];
      }
      out.color = geometry.stride >= kShapeColorStride ? Load32(v + 4) : 0xFFFFFFFF;
      out.factors = info.textured ? kFactorsTexture : kFactorsColor;
      if (geometry.stride == kShapeFactorsStride) {
        const uint32_t factors = Load32(v + 8);
        out.factors = info.textured ? factors : factors & kFactorsEdgeMask;
        if (info.two_textures) out.factors |= kFactorsEdgeMask;  // these don't fade their edge
      }
    }
  }

  void FinishFrame() {
    std::lock_guard<std::mutex> building_lock(building_mutex);
    if (!frame_native) {
      building.vertices.clear();  // this frame's 2D was drawn emulated
      building.draws.clear();
    }
    frame_native = pass_active.load() && (over_native_scene.load() || !needs_emulation);
    needs_emulation = false;
    pending_stencil_clear = false;
    {
      std::lock_guard<std::mutex> lock(finished_mutex);
      std::swap(finished, building);
      has_finished = true;
    }
    building.vertices.clear();
    building.draws.clear();
  }
};

Capture g_capture;

bool InScaleformRenderer(uint64_t return_address) {
  return return_address >= kScaleformRendererBegin && return_address < kScaleformRendererEnd;
}

}  // namespace

bool TakeUiFrame(UiFrame& out) {
  std::lock_guard<std::mutex> lock(g_capture.finished_mutex);
  if (!g_capture.has_finished) return false;
  std::swap(out, g_capture.finished);
  g_capture.has_finished = false;
  return true;
}

void SetUiPassState(bool active, bool over_native_scene) {
  g_capture.pass_active.store(active);
  g_capture.over_native_scene.store(over_native_scene);
}

void NoteUiClear(uint64_t caller, uint32_t flags, uint32_t stencil) {
  constexpr uint32_t kClearStencil = 0x20;
  if (!(flags & kClearStencil) || !InScaleformRenderer(caller)) return;
  std::lock_guard<std::mutex> lock(g_capture.building_mutex);
  g_capture.pending_stencil_clear = true;
  g_capture.pending_stencil_value = uint8_t(stencil);
}

void OnGuestFrameEnd() {
  {
    g_capture.FinishFrame();
    NoteSceneSwap();
  }
}

}  // namespace moto::native

using moto::native::g_capture;

// Resolve(device, flags, source rect, destination texture, ...): remember
// screen-copy destinations.
REX_HOOK_RAW(sub_82987C68) {
  const uint32_t destination =
      ctx.r6.u32 ? moto::native::NoteResolveDestination(ctx.r6.u32, ctx.r8.u32) : 0;
  moto::native::NoteResolve(ctx.r4.u32, ctx.r6.u32, destination, ctx.r8.u32);
  if (ctx.r6.u32) {
    uint32_t fetch[6];
    moto::native::LoadFetchConstant(ctx.r6.u32, fetch);
    std::lock_guard<std::mutex> lock(g_capture.resolve_mutex);
    g_capture.resolve_targets.insert(moto::native::FetchBaseAddress(fetch));
  }
  __imp__sub_82987C68(ctx, base);
}

// Scaleform selects a pixel shader (renderer r3, number r4).
REX_HOOK_RAW(sub_82466458) {
  using namespace moto::native;
  {
    t_shader_number = ctx.r4.u32;
    t_shader_object = Load32(ctx.r3.u32 + kRendererPixelShaders + (t_shader_number - 1) * 4);
  }
  __imp__sub_82466458(ctx, base);
}

// DrawPrimitiveUP(device, primitive, count, data, stride): text and images.
REX_HOOK_RAW(sub_82985228) {
  using namespace moto::native;
  if (InScaleformRenderer(ctx.lr) &&
      g_capture.Take(ctx.r3.u32, {.primitive = ctx.r4.u32,
                                  .count = ctx.r5.u32,
                                  .vertices = ctx.r6.u32,
                                  .stride = ctx.r7.u32})) {
    return;
  }
  __imp__sub_82985228(ctx, base);
}

// DrawIndexedPrimitiveUP(device, primitive, min index, vertex count, index
// count, indices, index format, vertices, stride on the stack): shapes.
REX_HOOK_RAW(sub_829857B0) {
  using namespace moto::native;
  constexpr u32 kStackStride = 84;
  if (InScaleformRenderer(ctx.lr) &&
      g_capture.Take(ctx.r3.u32, {.primitive = ctx.r4.u32,
                                  .count = ctx.r7.u32,
                                  .vertices = ctx.r10.u32,
                                  .stride = Load32(ctx.r1.u32 + kStackStride),
                                  .indices = ctx.r8.u32,
                                  .index_16bit = ctx.r9.u32 == kIndexFormat16})) {
    return;
  }
  __imp__sub_829857B0(ctx, base);
}

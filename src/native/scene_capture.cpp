// Native renderer: 3D frame capture. See scene_capture.h.

#include "native/scene_capture.h"
#include "game_clock.h"
#include "native/ui_capture.h"
#include "native/resolve_bridge.h"

#include "generated/default/motocross_funcs.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <span>
#include <unordered_map>

#include <rex/platform/perf.h>
#include <rex/hash.h>
#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>
#include <rex/xenos/texture.h>

#include "avatar/xe_compat.h"
#include "game_frame.h"
#include "native/native.h"

using rex::u32;

namespace moto::native {
namespace {

// The engine's mesh draw: its DrawIndexedVertices call returns here.
constexpr u32 kEngineMeshDrawReturn = 0x8255E244;
// The engine's DrawVertices call sites: sky, grass, crowd, particles; and
// full-screen rectangles (post-processing).
constexpr u32 kEngineVertexDrawReturn = 0x8255E31C;
constexpr u32 kEngineRectangleDrawReturn = 0x8255F0E4;
// The XMedia movie player's DrawVertices call (startup logos): two triangles
// with the picture as three textures (brightness and two color channels).
constexpr u32 kMoviePlayerDrawReturn = 0x82CA66E8;

// Device fields (docs/d3d_map.md).
constexpr u32 kDeviceFetchConstants = 1152;     // 24 bytes per fetch slot
constexpr u32 kDeviceVertexConstants = 1920;    // float4[256]
constexpr u32 kDevicePixelConstants = 6016;     // float4[256]
constexpr u32 kDeviceVertexDeclaration = 12240;
// Render state, as the game's D3D keeps it (found by comparing draws):
// RB_DEPTHCONTROL as last sent to the GPU (the game's z-enable and
// stencil-enable setters at 8296D7B0 / 8296D858 write their bits here).
constexpr u32 kDeviceDepthControl = 10548;
// PA_CL_VTE_CNTL. Its low bits turn on the viewport's scales and offsets;
// all clear (viewport off, setter 8296E2B8) means positions in pixels.
constexpr u32 kDeviceViewportControl = 10572;
constexpr u32 kViewportTransformBits = 0x3F;
constexpr u32 kDeviceBlendControl = 12280;  // RB_BLENDCONTROL layout
// D3DVIEWPORT9 floats x, y, width, height, min z, max z.
constexpr u32 kDeviceViewport = 13024;
constexpr u32 kDeviceBlendFlags = 12284;    // top bit: blending on
constexpr u32 kDeviceColorMask = 12292;     // render target 0 write mask, RGBA bits
constexpr u32 kDeviceIndexBuffer = 12812;
constexpr u32 kDevicePixelShader = 13068;
constexpr u32 kDeviceVertexShader = 13072;
constexpr u32 kSurfaceWidthOffset = 24;
// RB_COLOR_INFO / RB_DEPTH_INFO as the GPU gets them: low 12 bits are the
// EDRAM base, in 80x16-pixel tiles.
constexpr u32 kSurfaceEdramInfoOffset = 28;
// Render memory the surface takes, in bytes at 4 per pixel, padded to whole
// tiles.
constexpr u32 kSurfaceSizeOffset = 44;
constexpr u32 kTextureFetchConstantOffset = 0x1C;  // in texture objects
constexpr u32 kColorFormat32Float = 14;  // RB_COLOR_INFO's format of the shadow map target
constexpr u32 kPrimitiveTriangleList = 4;
constexpr u32 kPrimitiveTriangleStrip = 6;
constexpr u32 kPrimitiveRectangleList = 8;
constexpr u32 kPrimitiveQuadList = 13;

// Stream 0's vertex fetch constant: fetch slot 31, third pair of dwords.
constexpr u32 kStream0Fetch = kDeviceFetchConstants + 31 * 24 + 16;

// Vertex declaration object: element count at +0x18, then 12-byte elements
// from +0x34: {offset (stream in the high 16 bits), type, usage word}.
constexpr u32 kDeclarationCount = 0x18;
constexpr u32 kDeclarationElements = 0x34;

// Index buffer object: bit 31 of +0 = 32-bit indices; +24 = GPU address,
// +28 = size in bytes.
constexpr u32 kIndexBufferAddress = 24;
constexpr u32 kIndexBufferSize = 28;

u32 Load32(u32 address) { return xe::load_and_swap<u32>(xe::GuestPointer(address)); }
float LoadFloat(u32 address) { return xe::load_and_swap<float>(xe::GuestPointer(address)); }

u32 ToPhysical(u32 address) {
  return (address & 0x1FFFFFFF) + ((((address >> 20) & 0xFFF) + 0x200) & 0x1000);
}

// Why a draw at the mesh call site wasn't captured (logged every few seconds).
enum class Skip { kOutsideFrame, kPrimitive, kIndexBuffer, kState, kLayout, kShader, kCount };
constexpr const char* kSkipNames[] = {"outside frame", "primitive", "index buffer",
                                      "state",         "vertex layout", "shader"};
constexpr uint32_t kSkipLogFrames = 300;

// Strides from SetStreamSource, in bytes, per game thread (each thread sets
// up and issues its own draws). The shader microcode's fetch stride isn't
// updated in memory (Direct3D patches the copy it sends to the GPU), so draws
// pass the real strides to the shaders.
thread_local u32 t_stream_strides[kStreamCount] = {};

// Targets per game thread, from SetRenderTarget and SetDepthStencilSurface.
// Both threads draw through one D3D device, so its target fields hold
// whichever thread set them last.
thread_local u32 t_render_target = 0;
thread_local u32 t_depth_surface = 0;

// Which part of its frame the world thread is in (see NoteClear).
enum class FramePart {
  kOther,    // not captured: other threads, and the world thread before its first frame
  kGround,   // from the guest swap to the shadow map's clear; only the ground and the
             // sea's mirrored world are kept
  kShadows,  // from the shadow map's clear to the scene clear
  kScene,    // from the scene clear to the guest swap
};
thread_local FramePart t_frame_part = FramePart::kOther;

// With no surface set (the game's post passes size themselves with the
// viewport), the render memory counts as a whole frame, the biggest of them.
u32 SurfaceWidth(u32 surface) {
  return surface ? Load32(surface + kSurfaceWidthOffset) & 0x3FFF : kGameFrameWidth;
}

u32 SurfaceHeight(u32 surface) {
  const u32 width = surface ? SurfaceWidth(surface) : 0;
  return width ? Load32(surface + kSurfaceSizeOffset) / (width * 4) : kGameFrameHeight;
}

// Identifies a surface's contents: its EDRAM base and width (surfaces at
// one base with different widths lay pixels out differently). 0: none set.
u32 EdramKey(u32 surface) {
  if (!surface) return 0;
  return (Load32(surface + kSurfaceEdramInfoOffset) & 0xFFF) | SurfaceWidth(surface) << 12 |
         0x80000000u;
}

// The targets this thread has bound.
// RB_COLOR_INFO bits 16-19.
uint32_t ColorFormat(u32 surface) {
  return surface ? (Load32(surface + kSurfaceEdramInfoOffset) >> 16) & 0xF : 0;
}

SceneTarget CurrentTarget() {
  return {t_render_target,  SurfaceWidth(t_render_target), SurfaceHeight(t_render_target),
          EdramKey(t_render_target), t_depth_surface, SurfaceWidth(t_depth_surface),
          SurfaceHeight(t_depth_surface), EdramKey(t_depth_surface), ColorFormat(t_render_target)};
}

struct Capture {
  std::atomic<bool> active{false};

  // The game draws from two threads (world and HUD). building_mutex guards
  // everything the world thread's captures and the frame hand-off share.
  std::mutex building_mutex;
  SceneChunk building;
  std::unordered_map<u32, uint32_t> layout_by_declaration;  // this frame
  // (guest shader object, vertex declaration) -> hash. Direct3D patches a
  // vertex shader's fetch instructions for the declaration it is drawn with,
  // so one object has a different program per declaration.
  std::unordered_map<uint64_t, uint64_t> shader_hashes;
  uint64_t captured = 0;
  uint64_t skipped[size_t(Skip::kCount)] = {};
  uint32_t frames_since_log = 0;
  // Chunks with many draws reserve room for as many as the largest one had.
  static constexpr size_t kManyDraws = 64;
  size_t most_draws = 1024;

  // Finished chunks wait here, oldest first, until the emulated GPU executes
  // the resolve that ends them (see TakeSceneChunk). Guarded by
  // finished_mutex.
  struct ReadyChunk {
    uint32_t resolve_address;  // physical destination of the closing resolve
    uint64_t resolve_count;    // resolves to it so far, including this one
    SceneChunk chunk;
  };
  std::mutex finished_mutex;
  std::deque<ReadyChunk> ready;
  // Shaders from chunks dropped unseen: delivered with the next chunk taken.
  std::vector<ShaderContainer> pending_shaders;

  // Called with finished_mutex held.
  void DropOldest() {
    for (auto& shader : ready.front().chunk.new_shaders) {
      pending_shaders.push_back(std::move(shader));
    }
    ready.pop_front();
  }

  uint64_t ShaderHash(u32 object, u32 declaration) {
    const uint64_t key = (uint64_t(object) << 32) | declaration;
    auto it = shader_hashes.find(key);
    if (it != shader_hashes.end()) return it->second;
    ShaderContainer container;
    uint64_t hash = 0;
    if (RebuildShaderContainer(object, container)) {
      hash = container.hash;
      building.new_shaders.push_back(std::move(container));
    }
    shader_hashes.emplace(key, hash);
    return hash;
  }

  // Index of the declaration's layout in this frame, or -1 if unsupported.
  // Layouts only describe draws for logs and filters: vertex shaders fetch
  // their inputs (any stream) from guest memory themselves.
  int LayoutIndex(u32 declaration) {
    auto it = layout_by_declaration.find(declaration);
    if (it != layout_by_declaration.end()) return int(it->second);
    VertexLayout layout;
    const u32 count = Load32(declaration + kDeclarationCount);
    bool supported = count > 0 && count <= 16;
    for (u32 i = 0; supported && i < count; ++i) {
      const u32 element = declaration + kDeclarationElements + i * 12;
      const u32 offset = Load32(element);
      const u32 usage = Load32(element + 8);
      layout.elements.push_back({uint8_t(usage >> 16), uint8_t(usage >> 8), uint16_t(offset),
                                 Load32(element + 4), offset >> 16});
    }
    int index = -1;
    if (supported) {
      layout.hash = rex::HashXXH3(std::span<const uint8_t>(
          reinterpret_cast<const uint8_t*>(layout.elements.data()),
          layout.elements.size() * sizeof(VertexElement)));
      index = int(building.layouts.size());
      building.layouts.push_back(std::move(layout));
    }
    layout_by_declaration.emplace(declaration, uint32_t(index));
    return index;
  }

  void TryCapture(u32 device, u32 primitive, int32_t base_vertex, u32 start_index,
                  u32 index_count, bool indexed) {
    std::lock_guard<std::mutex> lock(building_mutex);
    const Skip reason =
        CaptureDraw(device, primitive, base_vertex, start_index, index_count, indexed);
    if (reason == Skip::kCount) {
      ++captured;
    } else {
      ++skipped[size_t(reason)];
    }
  }

  static void AppendFloats(FrameVector<float>& to, u32 address, u32 count) {
    const size_t size = to.size();
    to.resize(size + count);
    rex::xenos::CopySwapBlock(rex::xenos::Endian::k8in32, &to[size], xe::GuestPointer(address),
                              count * sizeof(float));
  }

  // Returns Skip::kCount when captured. Non-indexed draws pass the start
  // vertex as base_vertex and the vertex count as index_count.
  Skip CaptureDraw(u32 device, u32 primitive, int32_t base_vertex, u32 start_index,
                   u32 index_count, bool indexed) {
    if (t_frame_part == FramePart::kOther) return Skip::kOutsideFrame;
    const bool supported = indexed ? primitive == kPrimitiveTriangleList
                                   : primitive == kPrimitiveTriangleList ||
                                         primitive == kPrimitiveTriangleStrip ||
                                         primitive == kPrimitiveRectangleList ||
                                         primitive == kPrimitiveQuadList;
    if (!supported) return Skip::kPrimitive;
    const u32 index_buffer = indexed ? Load32(device + kDeviceIndexBuffer) : 0;
    if (indexed && !index_buffer) return Skip::kIndexBuffer;
    const u32 vertex_shader = Load32(device + kDeviceVertexShader);
    const u32 pixel_shader = Load32(device + kDevicePixelShader);
    if (!vertex_shader || !t_stream_strides[0]) return Skip::kState;
    const u32 declaration = Load32(device + kDeviceVertexDeclaration);
    const int layout = LayoutIndex(declaration);
    if (layout < 0) return Skip::kLayout;

    SceneDraw draw;
    draw.vertex_shader = ShaderHash(vertex_shader, declaration);
    if (pixel_shader) draw.pixel_shader = ShaderHash(pixel_shader, 0);
    if (!draw.vertex_shader || (pixel_shader && !draw.pixel_shader)) return Skip::kShader;
    draw.layout = uint32_t(layout);

    const u32 fetch0 = Load32(device + kStream0Fetch);
    const u32 fetch1 = Load32(device + kStream0Fetch + 4);
    draw.vertex_address = fetch0 & 0x1FFFFFFC;
    draw.vertex_size = ((fetch1 >> 2) & 0xFFFFFF) * 4;
    draw.vertex_endian = fetch1 & 3;
    draw.vertex_stride = t_stream_strides[0];
    std::memcpy(draw.stream_strides, t_stream_strides, sizeof(draw.stream_strides));
    if (indexed) {
      draw.index_address = ToPhysical(Load32(index_buffer + kIndexBufferAddress));
      draw.index_32bit = (Load32(index_buffer) & 0x80000000u) != 0;
      draw.index_buffer_size = Load32(index_buffer + kIndexBufferSize);
    } else {
      draw.generated_primitive = primitive;
      draw.index_32bit = true;
    }
    draw.start_index = start_index;
    draw.index_count = index_count;
    draw.base_vertex = base_vertex;
    draw.blend_control = Load32(device + kDeviceBlendControl);
    draw.blend_enable = (Load32(device + kDeviceBlendFlags) & 0x80000000u) != 0;
    draw.color_mask = Load32(device + kDeviceColorMask) & 0xF;
    draw.depth_control = Load32(device + kDeviceDepthControl);
    for (u32 i = 0; i < 6; ++i) draw.viewport[i] = LoadFloat(device + kDeviceViewport + i * 4);
    draw.positions_in_pixels =
        (Load32(device + kDeviceViewportControl) & kViewportTransformBits) == 0;

    for (u32 slot = 0; slot < 32; ++slot) {
      for (u32 i = 0; i < 6; ++i) {
        draw.fetch_constants[slot][i] = Load32(device + kDeviceFetchConstants + slot * 24 + i * 4);
      }
    }

    draw.first_constant = uint32_t(building.draws.size());
    if (building.draws.size() == kManyDraws) {
      building.draws.reserve(most_draws);
      building.vertex_constants.reserve(size_t(most_draws) * kVertexConstantCount);
      building.pixel_constants.reserve(size_t(most_draws) * kPixelConstantCount);
    }
    AppendFloats(building.vertex_constants, device + kDeviceVertexConstants, kVertexConstantCount);
    AppendFloats(building.pixel_constants, device + kDevicePixelConstants, kPixelConstantCount);
    building.steps.push_back({SceneStep::Kind::kDraw, uint32_t(building.draws.size())});
    building.draws.push_back(draw);
    return Skip::kCount;
  }

  void LogStats() {
    if (++frames_since_log < kSkipLogFrames) return;
    frames_since_log = 0;
    std::string skips;
    for (size_t i = 0; i < size_t(Skip::kCount); ++i) {
      if (skipped[i]) skips += std::string(" ") + kSkipNames[i] + " " + std::to_string(skipped[i] / kSkipLogFrames);
    }
    if (rex::platform::IsGPUTimingRequested()) REXLOG_INFO("Native scene capture: {}/frame captured; skipped per frame:{}",
                captured / kSkipLogFrames, skips.empty() ? " none" : skips);
    captured = 0;
    std::memset(skipped, 0, sizeof(skipped));
  }

  SceneCamera camera;  // latest from NoteSceneCamera; guarded by building_mutex
  float update_time = 0.0f;

  // Called with building_mutex held. Drops the captured steps but keeps the
  // shaders first seen in them for the render thread.
  void DiscardBuilding() {
    {
      std::lock_guard<std::mutex> lock(finished_mutex);
      for (auto& shader : building.new_shaders) pending_shaders.push_back(std::move(shader));
    }
    building = SceneChunk();
    layout_by_declaration.clear();
  }

  // Preview switched on: chunks queued before are stale.
  void Restart() {
    std::lock_guard<std::mutex> building_lock(building_mutex);
    DiscardBuilding();
    std::lock_guard<std::mutex> lock(finished_mutex);
    while (!ready.empty()) DropOldest();
  }

  // Called with building_mutex held.
  void AddTarget() {
    building.steps.push_back({SceneStep::Kind::kTarget, uint32_t(building.targets.size())});
    building.targets.push_back(CurrentTarget());
  }

  // Called with building_mutex held: ends the chunk at this resolve. The next
  // chunk starts by restating the target, so each chunk stands alone.
  void FinishChunk(const SceneResolve& resolve) {
    building.resolve = resolve;
    building.camera = camera;
    building.update_time = update_time;
    most_draws = std::max(most_draws, building.draws.size() + building.draws.size() / 8);
    {
      // About 20 resolves per frame, more with new ground; a few frames of latency.
      constexpr size_t kMaxReadyChunks = 160;
      std::lock_guard<std::mutex> lock(finished_mutex);
      ready.push_back({resolve.destination, ResolveCount(resolve.destination), std::move(building)});
      while (ready.size() > kMaxReadyChunks) DropOldest();
    }
    building = SceneChunk();
    layout_by_declaration.clear();
    AddTarget();
  }
};

Capture g_capture;

}  // namespace

// The game's CPU runs ahead of the emulated GPU, and the native passes read
// vertex data and rendered textures from the emulated GPU's memory. Replayed
// at the swap, a chunk could meet the next frame's offscreen passes already
// in that memory (terrain patches streak, holes open). So a chunk is replayed
// when the emulated GPU executes the resolve that ends it: right after the
// emulated draws it mirrors, before anything later. Resolves run in
// submission order, and the CPU counts them per destination (ResolveCount),
// so the n-th resolve to an address belongs to the chunk recorded with
// count n.
bool TakeSceneChunk(uint32_t resolve_address, uint64_t resolve_count, SceneChunk& out) {
  auto& c = g_capture;
  std::lock_guard<std::mutex> lock(c.finished_mutex);
  const auto found = std::ranges::find_if(c.ready, [&](const Capture::ReadyChunk& ready) {
    return ready.resolve_address == resolve_address && ready.resolve_count == resolve_count;
  });
  if (found == c.ready.end()) return false;
  // Chunks whose resolve already went by (skipped while the preview was
  // being switched) can't be replayed any more.
  for (auto passed = found - c.ready.begin(); passed > 0; --passed) c.DropOldest();
  out = std::move(c.ready.front().chunk);
  c.ready.pop_front();
  for (auto& shader : c.pending_shaders) out.new_shaders.push_back(std::move(shader));
  c.pending_shaders.clear();
  return true;
}

bool TakePendingShaders(std::vector<ShaderContainer>& out) {
  std::lock_guard<std::mutex> lock(g_capture.finished_mutex);
  if (g_capture.pending_shaders.empty()) return false;
  for (auto& shader : g_capture.pending_shaders) out.push_back(std::move(shader));
  g_capture.pending_shaders.clear();
  return true;
}

void SetSceneCaptureActive(bool active) {
  if (active && !g_capture.active.load()) g_capture.Restart();
  g_capture.active.store(active);
}

// Frame boundaries, on the world thread:
// - The shadow map's clear (color + depth on a 32-bit float target) opens the
//   frame. Until the scene clear only shadow map sized resolves count.
// - Before it come other offscreen passes. The ground's textures and the sea's
//   mirrored world are kept (see IsGround and IsMirror), the rest (reflections in the
//   menu) stays emulated.
// - The scene clear (color + depth on the 1280x720 target) starts the scene,
//   and opens the frame if it has no shadows.
// - Every resolve after it ends a chunk (see TakeSceneChunk).
// - The guest swap closes the frame; steps after its last resolve have no
//   visible effect and are dropped.
// The target is tracked per thread (t_render_target), and the HUD thread's
// stencil-only clears don't count.
// Unbinding render target 0 (surface 0) leaves the GPU's color target as it
// was (SetRenderTarget only adjusts mode bits), and the game draws its last
// post passes that way, so the previous surface stays the target.
void NoteRenderTarget(uint32_t index, uint32_t surface) {
  if (index != 0 || surface == 0) return;
  t_render_target = surface;
  if (t_frame_part == FramePart::kOther || !g_capture.active.load()) return;
  std::lock_guard<std::mutex> lock(g_capture.building_mutex);
  g_capture.AddTarget();
}

void NoteDepthStencil(uint32_t surface) {
  t_depth_surface = surface;
  if (t_frame_part == FramePart::kOther || !g_capture.active.load()) return;
  std::lock_guard<std::mutex> lock(g_capture.building_mutex);
  g_capture.AddTarget();
}

void NoteClear(uint32_t flags, uint32_t color, float depth, uint32_t stencil) {
  constexpr uint32_t kClearColor = 0x0F;
  constexpr uint32_t kClearDepth = 0x10;
  const bool full_clear = (flags & kClearColor) && (flags & kClearDepth) && t_render_target;
  FramePart part = t_frame_part;
  if (full_clear && part != FramePart::kScene) {
    if (SurfaceWidth(t_render_target) == kGameFrameWidth) {
      part = FramePart::kScene;
    } else if (ColorFormat(t_render_target) == kColorFormat32Float) {
      part = FramePart::kShadows;
    }
  }
  if (!g_capture.active.load() || part == FramePart::kOther) return;
  std::lock_guard<std::mutex> lock(g_capture.building_mutex);
  if (part != t_frame_part) {
    // Steps left over from an unfinished frame or from emulated passes.
    g_capture.DiscardBuilding();
    g_capture.AddTarget();
    t_frame_part = part;
  }
  auto& building = g_capture.building;
  building.steps.push_back({SceneStep::Kind::kClear, uint32_t(building.clears.size())});
  building.clears.push_back({flags, color, depth, stencil});
}

// The ground's passes, by what they end in: its colors with everything lying on it, then
// (not kept) smaller levels of that and a compressed copy of each level, and a height map
// with tire tracks. The game sets their render target in a way the hooks don't see, so it
// gets one of its own here.
static bool IsGround(SceneChunk& chunk, SceneResolve& resolve, uint32_t level) {
  constexpr uint32_t kFormat8888 = 6, kFormat16161616 = 26, kFormatDxt1 = 18;
  constexpr uint32_t kColorSize = 512, kHeightSize = 128, kBlockSize = 4;
  const uint32_t format = resolve.fetch[1] & 0x3F;
  const uint32_t width = (resolve.fetch[2] & 0x1FFF) + 1;
  const uint32_t height = ((resolve.fetch[2] >> 13) & 0x1FFF) + 1;
  if (level || resolve.flags & 4 || chunk.draws.empty() || width != height) return false;
  if (format == kFormat16161616 && width == kColorSize / kBlockSize && chunk.draws.size() == 1) {
    // Drawn as one pixel per block. From here on it's the texture that the ground reads.
    constexpr uint32_t kPitchShift = 22, kPitchMask = 0x1FF;
    const uint32_t pitch = (resolve.fetch[0] >> kPitchShift) & kPitchMask;
    resolve.fetch[0] = (resolve.fetch[0] & ~(kPitchMask << kPitchShift)) |
                       (pitch * kBlockSize) << kPitchShift;
    resolve.fetch[1] = (resolve.fetch[1] & ~0x3Fu) | kFormatDxt1;
    resolve.fetch[2] = (kColorSize - 1) | (kColorSize - 1) << 13;
    chunk.kind = SceneChunk::Kind::kGroundCompress;
  } else if (format == kFormat8888 && (width == kColorSize || width == kHeightSize) &&
             !chunk.clears.empty()) {
    chunk.kind = SceneChunk::Kind::kGround;
  } else {
    return false;
  }
  constexpr uint32_t kOwnMemory = 0xC0000000;  // no other surface's key
  SceneTarget target;
  target.surface = 1;
  target.width = width;
  target.height = height;
  target.edram = kOwnMemory;
  std::ranges::fill(chunk.targets, target);
  return true;
}

// The sea's mirrored world, the only picture of this size and format before the shadows.
static bool IsMirror(SceneChunk& chunk, const SceneResolve& resolve) {
  constexpr uint32_t kFormat8888 = 6, kWidth = 320, kHeight = 180;
  const uint32_t size = resolve.fetch[2];  // width - 1 and height - 1, 13 bits each
  if ((resolve.fetch[1] & 0x3F) != kFormat8888 || (size & 0x1FFF) + 1 != kWidth ||
      ((size >> 13) & 0x1FFF) + 1 != kHeight || chunk.draws.empty()) {
    return false;
  }
  chunk.kind = SceneChunk::Kind::kMirror;
  return true;
}

void NoteResolve(uint32_t flags, uint32_t texture_object, uint32_t destination, uint32_t level) {
  if (t_frame_part == FramePart::kOther || !texture_object || !destination) return;
  SceneResolve resolve;
  resolve.flags = flags;
  resolve.destination = destination;
  for (u32 i = 0; i < 6; ++i) {
    resolve.fetch[i] = Load32(texture_object + kTextureFetchConstantOffset + i * 4);
  }
  std::lock_guard<std::mutex> lock(g_capture.building_mutex);
  if (t_frame_part == FramePart::kGround && !IsGround(g_capture.building, resolve, level) &&
      !IsMirror(g_capture.building, resolve)) {
    g_capture.DiscardBuilding();
    g_capture.AddTarget();
    return;
  }
  if (t_frame_part == FramePart::kShadows) {
    const uint32_t size = resolve.fetch[2];  // 2D textures: width - 1, height - 1, 13 bits each
    if (!IsShadowMapSized((size & 0x1FFF) + 1, ((size >> 13) & 0x1FFF) + 1)) {
      g_capture.DiscardBuilding();
      g_capture.AddTarget();
      return;
    }
  }
  g_capture.FinishChunk(resolve);
}

void NoteSceneCamera(const SceneCamera& camera) {
  std::lock_guard<std::mutex> lock(g_capture.building_mutex);
  g_capture.camera = camera;
  g_capture.update_time = DrawnUpdateTime();
}

void NoteSceneSwap() {
  if (t_frame_part == FramePart::kOther) return;
  t_frame_part = FramePart::kGround;
  std::lock_guard<std::mutex> lock(g_capture.building_mutex);
  g_capture.LogStats();
  g_capture.DiscardBuilding();
  g_capture.AddTarget();
}

}  // namespace moto::native

using moto::native::g_capture;

// SetStreamSource(device, stream, vertex buffer, offset, stride): remember
// each stream's stride (it isn't in the fetch constant).
REX_HOOK_RAW(sub_8296F498) {
  if (ctx.r4.u32 < moto::native::kStreamCount) moto::native::t_stream_strides[ctx.r4.u32] = ctx.r7.u32;
  __imp__sub_8296F498(ctx, base);
}

// DrawIndexedVertices(device, primitive, base vertex, start index, index count).
REX_HOOK_RAW(sub_82985C68) {
  // Capture after the draw: Direct3D patches the vertex shader for the
  // current declaration inside the call. The arguments are saved first
  // because the call reuses the registers.
  const u32 device = ctx.r3.u32, primitive = ctx.r4.u32, start_index = ctx.r6.u32,
            index_count = ctx.r7.u32, caller = u32(ctx.lr);
  const int32_t base_vertex = int32_t(ctx.r5.u32);
  __imp__sub_82985C68(ctx, base);
  if (g_capture.active.load() &&
      caller == moto::native::kEngineMeshDrawReturn) {
    g_capture.TryCapture(device, primitive, base_vertex, start_index, index_count, true);
  }
}

namespace moto::native {

// Captured after the call, like indexed draws.
void CaptureVertexDraw(u32 caller, u32 device, u32 primitive, u32 start_vertex,
                       u32 vertex_count) {
  const bool in_scene = caller == kEngineVertexDrawReturn ||
                        caller == kEngineRectangleDrawReturn || caller == kMoviePlayerDrawReturn;
  if (!g_capture.active.load() || !in_scene) return;
  g_capture.TryCapture(device, primitive, int32_t(start_vertex), 0, vertex_count, false);
}

}  // namespace moto::native

// Clear(device, rect count, rects, flags, color, depth in f1, stencil in r9:
// the float takes r8's slot).
REX_HOOK_RAW(sub_82980958) {
  moto::native::NoteClear(ctx.r6.u32, ctx.r7.u32, float(ctx.f1.f64), ctx.r9.u32);
  moto::native::NoteUiClear(ctx.lr, ctx.r6.u32, ctx.r9.u32);
  __imp__sub_82980958(ctx, base);
}

// DrawVertices(device, primitive, start vertex, vertex count).
REX_HOOK_RAW(sub_82985850) {
  // The call reuses the argument registers; save them for the capture after it.
  const u32 caller = u32(ctx.lr), device = ctx.r3.u32, primitive = ctx.r4.u32,
            start_vertex = ctx.r5.u32, vertex_count = ctx.r6.u32;
  __imp__sub_82985850(ctx, base);
  moto::native::CaptureVertexDraw(caller, device, primitive, start_vertex, vertex_count);
}

// SetRenderTarget(device, index, surface): a jump to 8296FE18, which stores
// the surface at device+12816 + index*4.
REX_HOOK_RAW(sub_82970480) {
  moto::native::NoteRenderTarget(ctx.r4.u32, ctx.r5.u32);
  __imp__sub_82970480(ctx, base);
}

// SetDepthStencilSurface(device, surface): stored at device+12832. Both game
// threads share the device, so the capture tracks targets per thread.
REX_HOOK_RAW(sub_829701A8) {
  moto::native::NoteDepthStencil(ctx.r4.u32);
  __imp__sub_829701A8(ctx, base);
}

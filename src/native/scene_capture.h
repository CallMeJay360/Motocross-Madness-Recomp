// Native renderer: 3D frame capture.
//
// Records what the world thread renders: the sun's shadow map, then from the
// scene clear to the guest swap the 3D scene and the post-processing chain
// after it (sky fill, particles, bloom, tone mapping). Every step is kept in order: render
// target changes, clears, draws (shaders, buffers, constants, textures,
// state) and resolves, the copies out of render memory that later steps
// sample. The capture is cut at each resolve into chunks, and each chunk is
// replayed natively when the emulated GPU executes its resolve (see
// TakeSceneChunk). Other offscreen passes before the scene clear
// (reflections, terrain patches) stay emulated; their results reach the
// native passes through the resolve bridge.
//
// It does not replace the emulated draws, which still run underneath.

#pragma once

#include <cstdint>
#include <vector>

#include "native/frame_vector.h"
#include "native/graphics_settings.h"
#include "native/shader_translator.h"

namespace moto::native {

// One input of a vertex declaration (Direct3D's per-element description).
struct VertexElement {
  uint8_t usage = 0;        // D3DDECLUSAGE (0 position, 3 normal, 5 texcoord...)
  uint8_t usage_index = 0;
  uint16_t offset = 0;      // bytes from the vertex start
  uint32_t type = 0;        // Direct3D declaration type; low 6 bits = Xenos format
  uint32_t stream = 0;
};

struct VertexLayout {
  uint64_t hash = 0;
  std::vector<VertexElement> elements;
};

// Vertex streams Direct3D can bind; stream n reads vertex fetch constant 95 - n.
constexpr uint32_t kStreamCount = 16;

struct SceneDraw {
  uint64_t vertex_shader = 0;  // ShaderContainer::hash
  uint64_t pixel_shader = 0;   // 0: none, the draw only writes depth
  uint32_t layout = 0;         // index into SceneChunk::layouts

  uint32_t vertex_address = 0;  // physical
  uint32_t vertex_size = 0;     // bytes
  uint32_t vertex_stride = 0;
  uint32_t stream_strides[kStreamCount] = {};  // bytes, from SetStreamSource
  uint32_t vertex_endian = 0;   // Xenos endian mode of the stream
  // Non-indexed draws (DrawVertices) have no guest indices: the pass makes
  // them for this Xenos primitive (4 list, 6 strip, 8 rectangle list, 13
  // quad list); 0 means indices come from guest memory.
  uint32_t generated_primitive = 0;
  uint32_t index_address = 0;   // physical, big-endian indices
  bool index_32bit = false;
  uint32_t index_buffer_size = 0;
  uint32_t start_index = 0;
  uint32_t index_count = 0;     // generated draws: the vertex count
  int32_t base_vertex = 0;

  uint32_t blend_control = 0;  // RB_BLENDCONTROL layout
  bool blend_enable = false;
  uint32_t color_mask = 0xF;   // RGBA write bits
  uint32_t depth_control = 0;  // RB_DEPTHCONTROL layout
  // RB_STENCILREFMASK (ref, read mask, write mask bytes), front and back;
  // from the GPU at the chunk's replay (the game's D3D keeps them elsewhere).
  uint32_t stencil_ref_mask = 0x00FFFF00;
  // PA_SU_SC_MODE_CNTL from the GPU (bit 0 cull front, bit 1 cull back,
  // bit 2 clockwise front); 0 = no culling.
  uint32_t mode_control = 0;
  // From the GPU: moves the draw towards the camera or away from it, for things that lie
  // on others (ice on a wall). See NativeDrawContext.
  int32_t depth_bias = 0;
  float depth_bias_slope_scaled = 0.0f;
  // PA_SU_VTX_CNTL from the GPU; bit 0 clear = Direct3D 9 pixel centers.
  uint32_t vertex_control = 0;
  // RB_COLORCONTROL from the GPU (bits 0-2 alpha function, bit 3 alpha
  // test, bit 4 alpha to mask) and RB_ALPHA_REF.
  uint32_t color_control = 0;
  float alpha_ref = 0.0f;
  uint32_t booleans = 0;      // the vertex shader's first 16 boolean constants, then the pixel shader's
  uint32_t surface_info = 0;  // RB_SURFACE_INFO (bits 16-17: MSAA samples)
  // Viewport: x, y, width, height, min z, max z. The game reverses depth
  // with the depth range (min 1, max 0), not in its projection.
  float viewport[6] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
  // The vertex shader's positions are already in pixels (the movie player).
  bool positions_in_pixels = false;

  uint32_t fetch_constants[32][6] = {};  // all 32 fetch constant groups (textures 0-19, vertices)
  uint32_t first_constant = 0;         // into SceneChunk::*_constants
  // The mesh's bones, in SceneChunk::bones (see KeepStreams); 0 floats: none kept.
  uint32_t first_bone = 0;
  uint32_t bone_floats = 0;
  // Its vertices, in SceneChunk::vertices; 0 bytes: they stay in guest memory.
  uint32_t first_vertex_byte = 0;
  uint32_t vertex_bytes = 0;

  // A stream's vertex fetch constant, two dwords: three of them share a slot.
  static uint32_t VertexFetchIndex(uint32_t stream) { return (95 - stream) * 2; }
  const uint32_t* VertexFetch(uint32_t stream) const {
    return &fetch_constants[0][0] + VertexFetchIndex(stream);
  }
};

// The bound render targets: the game's color surface object (render target
// 0) and depth-stencil surface object, 0 when none is set, with their sizes.
// Surfaces are views of render memory (EDRAM): objects at the same EDRAM
// base share contents (the post passes test against the scene's depth
// through their own depth object), so the native mirrors are keyed by
// *_edram (see EdramKey), not by object. Post passes draw with no depth.
struct SceneTarget {
  uint32_t surface = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t edram = 0;
  uint32_t depth_surface = 0;
  uint32_t depth_width = 0;
  uint32_t depth_height = 0;
  uint32_t depth_edram = 0;
  uint32_t color_format = 0;  // xenos::ColorRenderTargetFormat (RB_COLOR_INFO)
};

// Clear(flags, color, depth) of the current target. Flags: 0x0F color
// channels, 0x10 depth, 0x20 stencil.
struct SceneClear {
  uint32_t flags = 0;
  uint32_t color = 0;  // D3DCOLOR, ARGB
  float depth = 0.0f;
  uint32_t stencil = 0;
};

// A copy from the current target into a texture. Flags 4: from depth.
struct SceneResolve {
  uint32_t flags = 0;
  uint32_t destination = 0;    // physical base address
  uint32_t fetch[6] = {};      // the destination texture's fetch constant
  // Set at replay from RB_COPY_DEST_INFO: the resolve swaps red and blue on
  // the way to memory (the game's fetch swizzle swaps them back).
  bool swap_red_blue = false;
};

struct SceneStep {
  enum class Kind : uint8_t { kTarget, kClear, kDraw };
  Kind kind;
  uint32_t index;  // into SceneChunk::targets, clears or draws
};

// The player's camera, all zero before the first one. Both are 4x4 matrices for
// row vectors.
struct SceneCamera {
  float world[16] = {};  // camera to world: right, up, back, position
  float projection[16] = {};
};

// The steps up to and including one resolve.
struct SceneChunk {
  enum class Kind : uint8_t {
    kPicture,         // part of the frame's picture
    kMirror,          // the world mirrored at sea level, for the sea's reflections
    // The nearby ground's textures. The game draws them when they change, and keeps them.
    kGround,
    kGroundCompress,  // compresses the one just drawn; native keeps a copy instead
  };
  Kind kind = Kind::kPicture;
  std::vector<SceneStep> steps;
  std::vector<SceneTarget> targets;
  std::vector<SceneClear> clears;
  FrameVector<SceneDraw> draws;
  SceneResolve resolve;  // ends the chunk
  SceneCamera camera;
  float update_time = 0.0f;  // see DrawnUpdateTime
  std::vector<VertexLayout> layouts;
  // Shader constants per draw, already little-endian: 256 vertex and 224
  // pixel float4 registers (XenosRecomp's constant buffer sizes).
  FrameVector<float> vertex_constants;
  FrameVector<float> pixel_constants;
  FrameVector<float> bones;
  FrameVector<uint8_t> vertices;  // as in guest memory
  // Shaders first seen in this chunk (the render thread translates them).
  std::vector<ShaderContainer> new_shaders;
};

// Whether a resolve of this size is the sun's shadow map or its blurred copy;
// the game has no other targets of this shape.
constexpr bool IsShadowMapSized(uint32_t width, uint32_t height) {
  return width == kGameShadowMapSize && height == kGameShadowMapSize;
}

constexpr uint32_t kVertexConstantCount = 256 * 4;
constexpr uint32_t kPixelConstantCount = 224 * 4;

// GPU thread, when the emulated GPU executes a resolve: takes the captured
// chunk that resolve ends, if any (see scene_capture.cpp).
bool TakeSceneChunk(uint32_t resolve_address, uint64_t resolve_count, SceneChunk& out);

// GPU thread: shaders from chunks dropped without being drawn.
bool TakePendingShaders(std::vector<ShaderContainer>& out);

// Render thread: whether the game thread should capture (preview on).
void SetSceneCaptureActive(bool active);

// Game thread, after DrawVertices(device, primitive, start vertex, count).
void CaptureVertexDraw(uint32_t caller, uint32_t device, uint32_t primitive,
                       uint32_t start_vertex, uint32_t vertex_count);

// Game thread, at SetRenderTarget(device, index, surface). Only render
// target 0 is mirrored; the game draws no multiple-target passes.
void NoteRenderTarget(uint32_t index, uint32_t surface);

// Game thread, at SetDepthStencilSurface(device, surface).
void NoteDepthStencil(uint32_t surface);

// Game thread, at Clear(device, ..., flags, color, depth, stencil). The
// world thread's shadow map clear or scene clear starts a captured frame.
void NoteClear(uint32_t flags, uint32_t color, float depth, uint32_t stencil);

// Game thread, at Resolve(device, flags, ..., destination texture object).
// destination: its physical base address.
void NoteResolve(uint32_t flags, uint32_t texture_object, uint32_t destination, uint32_t level);

// Game thread, once per frame before the scene.
void NoteSceneCamera(const SceneCamera& camera);

// Game thread, at the guest swap: ends the captured frame.
void NoteSceneSwap();

}  // namespace moto::native

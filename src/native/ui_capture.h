// Native renderer: 2D capture (menus and HUD).
//
// Scaleform, the game's menu and HUD library, draws two kinds of geometry:
//   text and images  DrawPrimitiveUP, float vertices with a texture coordinate
//   shapes           DrawIndexedPrimitiveUP, compact 16-bit vertices with an
//                    optional color and edge factors
// The capture turns both into one vertex format and copies them with the state
// they use into a frame list; the 2D pass replays the finished list on the
// render thread. While the 2D pass is active, captured draws are not sent to
// the emulated GPU. Details: docs/d3d_map.md.

#pragma once

#include <cstdint>
#include <vector>

namespace moto::native {

struct UiVertex {
  float position[4];  // Scaleform units (twips), transformed by position_rows
  float uv[2];
  float second_uv[2];  // for the second texture of a two-texture shape
  uint32_t color;    // RGBA bytes
  // Shapes, as RGBA bytes: blue blends from the vertex color, or the second
  // texture (0) to the texture (1), alpha fades the shape's anti-aliased edge.
  uint32_t factors;
};

// What a draw's pixel shader computes. color_mul and color_add are applied to
// the first color of each line.
enum class UiShader : uint8_t {
  kShape,  // mix(vertex color or second texture, texture, factors.b); alpha * factors.a
  kText,   // vertex color; alpha * texture alpha
};

struct UiViewport {
  float x = 0, y = 0, width = 0, height = 0;  // guest frame pixels
};

struct UiDraw {
  uint32_t first_vertex = 0;
  uint32_t vertex_count = 0;
  float position_rows[4][4] = {};  // vertex shader c0-c3: clip = rows * position
  float color_mul[4] = {};         // pixel shader c2
  float color_add[4] = {};         // pixel shader c3
  UiShader shader = UiShader::kShape;
  bool multiply = false;           // fades to white by alpha, for multiply blending
  uint32_t blend_control = 0;      // GPU RB_BLENDCONTROL value
  bool blend_enable = false;
  uint32_t color_mask = 0xF;       // written channels, RGBA bits
  // Masks: Scaleform draws a mask's shape into the stencil buffer only, then
  // tests the masked draws against it.
  uint32_t depth_control = 0;      // GPU RB_DEPTHCONTROL, stencil bits only
  uint32_t stencil_ref_mask = 0;   // GPU RB_STENCILREFMASK
  bool clear_stencil = false;      // clear to clear_stencil_value first
  uint8_t clear_stencil_value = 0;
  bool textured = false;
  uint32_t texture_fetch[6] = {};  // GPU texture fetch constant, host byte order
  bool two_textures = false;
  uint32_t second_texture_fetch[6] = {};
  UiViewport viewport;
};

struct UiFrame {
  std::vector<UiVertex> vertices;
  std::vector<UiDraw> draws;
};

// Render thread: copies the newest finished frame into out. Returns false when
// no new frame finished since the last call (keep drawing the previous one).
bool TakeUiFrame(UiFrame& out);

// Render thread. active: the 2D pass is drawing; while false every draw goes to
// the emulated GPU. over_native_scene: the native 3D scene covers the emulated
// image, so 2D draws left to the emulated GPU would not be seen.
void SetUiPassState(bool active, bool over_native_scene);

// Game threads: a Direct3D Clear call and its return address.
void NoteUiClear(uint64_t caller, uint32_t flags, uint32_t stencil);

}  // namespace moto::native

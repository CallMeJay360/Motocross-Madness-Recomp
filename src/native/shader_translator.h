// Native renderer: Xbox 360 shader translation.
//
// Turns a guest shader object (what the game hands Direct3D's SetVertexShader /
// SetPixelShader) into native DXIL:
//   1. Rebuild the original shader container from guest memory. Direct3D keeps
//      the container's virtual part (header, constant table, shader info)
//      inside the object and its physical part (microcode, literal constants)
//      in GPU memory.
//   2. Convert it to HLSL with XenosRecomp (thirdparty/XenosRecomp, MIT) and
//      our shader_common.h (tools/xenos_recomp).
//   3. Compile the HLSL with DXC (dxcompiler.dll, loaded at run time).
//
// Translation is slow (milliseconds), so callers cache the results.

#pragma once

#include <cstdint>
#include <vector>

namespace moto::native {

// Compile-time shader options (SPEC_CONSTANT_* in shader_common.h).
constexpr uint32_t kSpecPackedNormals = 1u << 0;
constexpr uint32_t kSpecAlphaTest = 1u << 1;
constexpr uint32_t kSpecAlphaToMask = 1u << 5;
// Not in shader_common.h: adds the code itself, see reflections.h.
constexpr uint32_t kSpecReflections = 1u << 6;
// Reflections in two steps, for a lower resolution: only find them, then draw with those.
constexpr uint32_t kSpecFindReflections = 1u << 3;
constexpr uint32_t kSpecFoundReflections = 1u << 4;
constexpr uint32_t kSpecEarlierPlace = 1u << 7;  // the same, see motion_vectors.h

struct ShaderContainer {
  bool is_pixel = false;
  uint64_t hash = 0;  // identifies the shader across runs
  std::vector<uint8_t> bytes;
  // What the shader does with the pixel size in its constant 0, if it has one
  // (set by ScenePass::KeepShaders, see ScenePass::AdaptConstants).
  bool takes_pixel_size = false;
  bool blurs_screen = false;
  // How many of its float registers it reads, from the first on (set by
  // ScenePass::KeepShaders). Few read more than 40 of the 224 or 256.
  uint32_t constant_registers = 0;
  // The texture slots it reads, a bit for each (set by ScenePass::KeepShaders). The game
  // leaves textures of earlier passes in the others.
  uint32_t texture_slots = 0;
  // Vertex shaders: the first registers of the model-to-world and the
  // model-to-screen matrix, -1 if it has none (set by ScenePass::KeepShaders).
  int model_matrix = -1;
  int screen_matrix = -1;
  int projection = -1;  // the last matrix on the way to the screen
  // Set for the ground's shaders: where the tile lies, and the matrices of the
  // sun's shadow, -1 if it has none.
  int ground_tile = -1;
  int shadow_matrices = -1;
  // Registers that bend the mesh from frame to frame: wind, shaking, morphing.
  std::vector<int> bending;
  // Spectators: picks the row of their pose in a texture (y), -1 if it has none.
  int pose_row = -1;
};

// The first float register of a constant by its name in the shader, -1 if the
// shader doesn't have it.
int FindConstant(const ShaderContainer& container, const char* name);

// One past the last float register that the shader reads.
uint32_t CountConstantRegisters(const ShaderContainer& container);

// The texture slots that the shader reads, a bit for each.
uint32_t FindTextureSlots(const ShaderContainer& container);

// Rebuilds the container of a guest shader object. False if the object
// doesn't look like a shader.
bool RebuildShaderContainer(uint32_t shader_object, ShaderContainer& out);

// The size of the container's microcode, which is its last part.
size_t MicrocodeBytes(const ShaderContainer& container);

// Translates and compiles a container to DXIL (shader model 6.0). False on
// failure (logged).
bool TranslateShader(const ShaderContainer& container, uint32_t spec_constants,
                     std::vector<uint8_t>& dxil);

// Compiles the geometry shader that completes Xenos rectangle lists (three
// corners given, the fourth implied) for translated shaders. False on failure
// (logged).
bool CompileRectangleShader(std::vector<uint8_t>& dxil);

// Compiles a pixel shader of our own to go with translated vertex shaders. name:
// for the error log.
bool CompilePixelShader(const char* name, const char* hlsl, std::vector<uint8_t>& dxil);

}  // namespace moto::native

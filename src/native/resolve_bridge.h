// Native renderer: bridge to textures the emulated renderer produced.
//
// Some textures the game samples are not loaded from disk but rendered on the
// GPU and copied out of render memory with a resolve (terrain patches,
// heightfields with tire tracks, the shadow map). Until those passes are
// native, the emulated renderer still draws them, and the result exists only
// in the emulated GPU's memory. This bridge reads them from there on the GPU
// (Device::GuestGpuMemory) and untiles them into native textures, so no
// copy back to guest RAM is needed.

#pragma once

#include <cstdint>
#include <unordered_map>

#include <rex/gpu/native_rhi.h>

namespace moto::native {

// Game thread (Resolve hook): the game resolved into this texture object.
// Returns the destination's physical base address.
// level: which of its levels; 0 is the full size.
uint32_t NoteResolveDestination(uint32_t texture_object, uint32_t level);

// Any thread: how often the game has resolved into this physical base address
// (0 = never, the texture's data comes from the CPU).
uint64_t ResolveCount(uint32_t physical_base);

// Any thread: whether what the game last resolved to this address is still there, and not a
// texture it loaded into the same memory since (after leaving a map, for one).
bool HoldsResolve(uint32_t physical_base);

class ResolvedTextureCache {
 public:
  bool Init(rex::gpu::nrhi::Device& device);

  // Returns a native copy of a resolved texture, untiled again if the game
  // resolved into it since, or nullptr if its format isn't handled. Records
  // a render pass: call outside other render target passes. texture, if
  // given, receives the copy itself (pixel-shader-resource state).
  rex::gpu::nrhi::TextureView* Get(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd,
                                   const uint32_t fetch[6],
                                   rex::gpu::nrhi::Texture** texture = nullptr);

  // Call once per frame: frees textures unused for a while.
  void EndFrame(rex::gpu::nrhi::Device& device);

 private:
  struct Entry {
    rex::gpu::nrhi::Texture* texture = nullptr;
    rex::gpu::nrhi::TextureView* view = nullptr;
    uint64_t resolve_count = 0;
    uint64_t resolve_frame = 0;  // frame the resolve count last changed
    uint64_t last_used_frame = 0;
  };

  rex::gpu::nrhi::Pipeline* PipelineFor(rex::gpu::nrhi::Device& device,
                                        rex::gpu::nrhi::Format format);

  rex::gpu::nrhi::BindingLayout* layout_ = nullptr;
  rex::gpu::nrhi::Shader* vs_ = nullptr;
  rex::gpu::nrhi::Shader* ps_ = nullptr;
  std::unordered_map<uint32_t, rex::gpu::nrhi::Pipeline*> pipelines_;  // by format
  std::unordered_map<uint64_t, Entry> entries_;                          // by fetch constant
  uint64_t frame_ = 1;
};

}  // namespace moto::native

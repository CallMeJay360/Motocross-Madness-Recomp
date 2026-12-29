// Native renderer: what effects drawn over the whole picture share.

#pragma once

#include <cstdint>

#include <rex/gpu/native_rhi.h>

namespace moto::native {

// An image an effect draws into and reads back later. Kept in the
// pixel-shader-resource state.
struct EffectImage {
  rex::gpu::nrhi::Texture* texture = nullptr;
  rex::gpu::nrhi::TextureView* view = nullptr;

  // Makes the image, or makes it again if the size changed. usage: TextureUsage bits.
  bool Resize(rex::gpu::nrhi::Device& device, uint32_t width, uint32_t height,
              rex::gpu::nrhi::Format format,
              uint32_t usage = rex::gpu::nrhi::kTextureUsageRenderTarget);
};

// Shaders, pipelines and draws for one effect. Its HLSL has a vertex shader
// VsMain that makes one screen-covering triangle from SV_VertexID, constants at
// b0, up to 3 textures from t0, a point sampler at s0 and a linear one at s1.
class FullscreenPass {
 public:
  static constexpr uint32_t kTextureCount = 3;
  using Textures = rex::gpu::nrhi::TextureView* const[kTextureCount];

  // name: for error logs. hlsl has to stay valid. constant_bytes: at b0.
  bool Init(rex::gpu::nrhi::Device& device, const char* name, const char* hlsl,
            uint32_t constant_bytes);

  // A pipeline that fills an image of this format, or nullptr.
  rex::gpu::nrhi::Pipeline* CreatePipeline(rex::gpu::nrhi::Device& device, const char* entry_point,
                                           rex::gpu::nrhi::Format format);
  // One that multiplies the color already there and leaves alpha alone.
  rex::gpu::nrhi::Pipeline* CreateMultiplyPipeline(rex::gpu::nrhi::Device& device,
                                                   const char* entry_point,
                                                   rex::gpu::nrhi::Format format);

  // Draws over the whole image. It can't be one of the textures.
  void Draw(rex::gpu::nrhi::Cmd& cmd, const EffectImage& image, rex::gpu::nrhi::Pipeline* pipeline,
            const Textures& textures, const void* constants);
  // Draws over the top left width x height pixels of the bound render target.
  void DrawToTarget(rex::gpu::nrhi::Cmd& cmd, uint32_t width, uint32_t height,
                    rex::gpu::nrhi::Pipeline* pipeline, const Textures& textures,
                    const void* constants);

 private:
  rex::gpu::nrhi::Pipeline* CreatePipeline(rex::gpu::nrhi::Device& device, const char* entry_point,
                                           rex::gpu::nrhi::Format format,
                                           const rex::gpu::nrhi::BlendStateDesc& blend);

  const char* name_ = "";
  const char* hlsl_ = nullptr;
  uint32_t constant_count_ = 0;  // 32-bit values
  rex::gpu::nrhi::BindingLayout* layout_ = nullptr;
  rex::gpu::nrhi::Shader* vertex_shader_ = nullptr;
};

}  // namespace moto::native

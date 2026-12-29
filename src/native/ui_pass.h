// Native renderer: the 2D pass.
//
// Replays a captured 2D frame (ui_capture.h) on top of the presented image
// with one small shader pair that does what Scaleform's Xbox 360 shaders do
// (UiShader). Draws are drawn at the output resolution, so the 2D layer stays
// sharp at any render scale.

#pragma once

#include <compare>
#include <cstdint>
#include <map>

#include <rex/gpu/native_output.h>
#include <rex/gpu/native_rhi.h>

#include "native/ui_capture.h"
#include "native/ui_textures.h"

namespace moto::native {

class UiPass {
 public:
  bool Init(rex::gpu::nrhi::Device& device);
  void Draw(const rex::gpu::NativeOutputContext& context, const UiFrame& frame);

 private:
  // The GPU state a pipeline is built from.
  struct PipelineKey {
    uint32_t blend_control;
    bool blend_enable;
    uint32_t color_mask;
    uint32_t depth_control;
    uint32_t stencil_masks;
    bool stencil_target;
    auto operator<=>(const PipelineKey&) const = default;
  };

  rex::gpu::nrhi::Pipeline* PipelineFor(rex::gpu::nrhi::Device& device, const UiDraw& draw,
                                        bool stencil_target);
  // The stencil buffer for masks, at the output's size.
  rex::gpu::nrhi::Texture* StencilTarget(rex::gpu::nrhi::Device& device, uint32_t width,
                                         uint32_t height);
  rex::gpu::nrhi::Buffer* UploadVertices(rex::gpu::nrhi::Device& device, const UiFrame& frame);

  rex::gpu::nrhi::BindingLayout* layout_ = nullptr;
  rex::gpu::nrhi::Shader* vs_ = nullptr;
  rex::gpu::nrhi::Shader* ps_ = nullptr;
  std::map<PipelineKey, rex::gpu::nrhi::Pipeline*> pipelines_;
  rex::gpu::nrhi::Texture* stencil_ = nullptr;
  uint32_t stencil_width_ = 0;
  uint32_t stencil_height_ = 0;
  UiTextureCache textures_{/*small_changes=*/true};
};

}  // namespace moto::native

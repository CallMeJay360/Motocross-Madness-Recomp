// Native renderer: what effects drawn over the whole picture share. See
// fullscreen_pass.h.

#include "native/fullscreen_pass.h"

namespace moto::native {
namespace nrhi = rex::gpu::nrhi;
namespace {
constexpr uint32_t kParamConstants = 0;
constexpr uint32_t kParamTextures = 1;
}  // namespace

bool EffectImage::Resize(nrhi::Device& device, uint32_t width, uint32_t height,
                         nrhi::Format format,
                         uint32_t usage) {
  if (view && texture->width() == width && texture->height() == height) return true;
  device.DestroyDeferred(view);
  device.DestroyDeferred(texture);
  *this = {};
  nrhi::TextureDesc desc;
  desc.width = width;
  desc.height = height;
  desc.format = format;
  desc.usage = usage;
  desc.initial_state = nrhi::ResourceState::kPixelShaderResource;
  texture = device.CreateTexture(desc);
  if (!texture) return false;
  view = device.CreateTextureView(texture, nrhi::TextureViewDesc{});
  return view != nullptr;
}

bool FullscreenPass::Init(nrhi::Device& device, const char* name, const char* hlsl,
                          uint32_t constant_bytes) {
  name_ = name;
  hlsl_ = hlsl;
  constant_count_ = constant_bytes / 4;
  nrhi::BindingLayoutDesc layout;
  layout.params[kParamConstants].kind = nrhi::BindingParamKind::kConstants;
  layout.params[kParamConstants].count = constant_count_;
  layout.params[kParamConstants].visibility = nrhi::Visibility::kPixel;
  layout.params[kParamTextures].kind = nrhi::BindingParamKind::kTextureTable;
  layout.params[kParamTextures].count = kTextureCount;
  layout.params[kParamTextures].visibility = nrhi::Visibility::kPixel;
  layout.param_count = 2;
  layout.static_samplers[0] = {0, nrhi::Filter::kPoint, nrhi::AddressMode::kClamp, 1};
  layout.static_samplers[1] = {1, nrhi::Filter::kLinear, nrhi::AddressMode::kClamp, 1};
  layout.static_sampler_count = 2;
  layout.allow_input_layout = false;
  layout_ = device.CreateBindingLayout(layout);

  nrhi::ShaderDesc desc;
  desc.stage = nrhi::ShaderStage::kVertex;
  desc.name = name_;
  desc.hlsl_source = hlsl_;
  desc.entry_point = "VsMain";
  vertex_shader_ = device.CreateShader(desc);
  return layout_ && vertex_shader_;
}

nrhi::Pipeline* FullscreenPass::CreatePipeline(nrhi::Device& device, const char* entry_point,
                                               nrhi::Format format,
                                               const nrhi::BlendStateDesc& blend) {
  nrhi::ShaderDesc shader;
  shader.stage = nrhi::ShaderStage::kPixel;
  shader.name = name_;
  shader.hlsl_source = hlsl_;
  shader.entry_point = entry_point;
  nrhi::GraphicsPipelineDesc desc;
  desc.layout = layout_;
  desc.vs = vertex_shader_;
  desc.ps = device.CreateShader(shader);
  desc.rtv_format = format;
  desc.blend = blend;
  return desc.ps ? device.CreateGraphicsPipeline(desc) : nullptr;
}

nrhi::Pipeline* FullscreenPass::CreatePipeline(nrhi::Device& device, const char* entry_point,
                                               nrhi::Format format) {
  return CreatePipeline(device, entry_point, format, nrhi::BlendStateDesc{});
}

nrhi::Pipeline* FullscreenPass::CreateMultiplyPipeline(nrhi::Device& device,
                                                       const char* entry_point,
                                                       nrhi::Format format) {
  nrhi::BlendStateDesc blend;
  blend.enable = true;
  blend.src = nrhi::BlendFactor::kZero;
  blend.dst = nrhi::BlendFactor::kSrcColor;
  blend.write_mask = 0x7;
  return CreatePipeline(device, entry_point, format, blend);
}

void FullscreenPass::DrawToTarget(nrhi::Cmd& cmd, uint32_t width, uint32_t height,
                                  nrhi::Pipeline* pipeline, const Textures& textures,
                                  const void* constants) {
  nrhi::Viewport viewport;
  viewport.width = float(width);
  viewport.height = float(height);
  cmd.SetViewport(viewport);
  nrhi::Rect scissor;
  scissor.right = int32_t(width);
  scissor.bottom = int32_t(height);
  cmd.SetScissor(scissor);
  cmd.SetBindingLayout(layout_);
  cmd.SetPipeline(pipeline);
  cmd.SetRootConstants(kParamConstants, constant_count_, constants, 0);
  cmd.SetTextures(kParamTextures, textures, kTextureCount);
  cmd.SetPrimitiveTopology(nrhi::PrimitiveTopology::kTriangleList);
  cmd.Draw(3, 0);
}

void FullscreenPass::Draw(nrhi::Cmd& cmd, const EffectImage& image, nrhi::Pipeline* pipeline,
                          const Textures& textures, const void* constants) {
  cmd.Barrier(image.texture, nrhi::ResourceState::kPixelShaderResource,
              nrhi::ResourceState::kRenderTarget);
  cmd.FlushBarriers();
  cmd.SetRenderTargets(image.texture, nullptr);
  DrawToTarget(cmd, image.texture->width(), image.texture->height(), pipeline, textures,
               constants);
  cmd.Barrier(image.texture, nrhi::ResourceState::kRenderTarget,
              nrhi::ResourceState::kPixelShaderResource);
  cmd.FlushBarriers();
}

}  // namespace moto::native

// Native renderer: the 2D pass. See ui_pass.h.

#include "native/ui_pass.h"

#include <algorithm>
#include <chrono>
#include <span>
#include <cstring>
#include <vector>

#include <rex/hash.h>
#include <rex/logging/log_category.h>
#include <rex/xenos/fetch.h>

#include "game_frame.h"
#include "native/gpu_state.h"

namespace moto::native {
namespace {

namespace nrhi = rex::gpu::nrhi;

constexpr char kUiShaderHlsl[] = R"(
cbuffer Draw : register(b0) {
  float4 position_rows[4];
  float4 color_mul;
  float4 color_add;
  float4 flags;  // x: text shader, y: wrap addressing, z: multiply, w: two textures (2: wrapped)
};
Texture2D image : register(t0);
Texture2D second_image : register(t1);
SamplerState clamp_sampler : register(s0);
SamplerState wrap_sampler : register(s1);

struct VsIn {
  float4 position : POSITION;
  float2 uv : TEXCOORD0;
  float2 second_uv : TEXCOORD1;
  float4 color : COLOR0;
  float4 factors : COLOR1;
};
struct VsOut {
  float4 position : SV_Position;
  float2 uv : TEXCOORD0;
  float2 second_uv : TEXCOORD1;
  float4 color : COLOR0;
  float4 factors : COLOR1;
};

VsOut VsMain(VsIn input) {
  VsOut output;
  output.position = float4(dot(position_rows[0], input.position),
                           dot(position_rows[1], input.position),
                           dot(position_rows[2], input.position),
                           dot(position_rows[3], input.position));
  output.uv = input.uv;
  output.second_uv = input.second_uv;
  output.color = input.color;
  output.factors = input.factors;
  return output;
}

float4 PsMain(VsOut input) : SV_Target {
  float4 texel = flags.y > 0.5 ? image.Sample(wrap_sampler, input.uv)
                               : image.Sample(clamp_sampler, input.uv);
  const bool text = flags.x > 0.5;
  float4 base = input.color;
  if (flags.w > 0.5) {
    base = flags.w > 1.5 ? second_image.Sample(wrap_sampler, input.second_uv)
                         : second_image.Sample(clamp_sampler, input.second_uv);
  }
  float4 color = text ? input.color : lerp(base, texel, input.factors.b);
  color = color * color_mul + color_add;
  color.a *= text ? texel.a : input.factors.a;
  if (flags.z > 0.5) return float4(lerp(1.0, color.rgb, color.a), 1.0);
  return color;
}
)";

struct DrawConstants {
  float position_rows[4][4];
  float color_mul[4];
  float color_add[4];
  float flags[4];
};
constexpr uint32_t kDrawConstantCount = sizeof(DrawConstants) / 4;
constexpr uint32_t kParamConstants = 0;
constexpr uint32_t kParamTexture = 1;

constexpr nrhi::Format kStencilFormat = nrhi::Format::kD32_FLOAT_S8;

bool TextureWraps(const uint32_t fetch[6]) {
  rex::xenos::TextureFetch f;
  std::memcpy(&f, fetch, sizeof(f));
  return f.clamp_x == rex::xenos::ClampMode::kRepeat;
}

}  // namespace

bool UiPass::Init(nrhi::Device& device) {
  nrhi::BindingLayoutDesc layout_desc;
  layout_desc.params[kParamConstants].kind = nrhi::BindingParamKind::kConstants;
  layout_desc.params[kParamConstants].shader_register = 0;
  layout_desc.params[kParamConstants].count = kDrawConstantCount;
  layout_desc.params[kParamTexture].kind = nrhi::BindingParamKind::kTextureTable;
  layout_desc.params[kParamTexture].shader_register = 0;
  layout_desc.params[kParamTexture].count = 2;
  layout_desc.params[kParamTexture].visibility = nrhi::Visibility::kPixel;
  layout_desc.param_count = 2;
  layout_desc.static_samplers[0] = {0, nrhi::Filter::kLinear, nrhi::AddressMode::kClamp, 1};
  layout_desc.static_samplers[1] = {1, nrhi::Filter::kLinear, nrhi::AddressMode::kWrap, 1};
  layout_desc.static_sampler_count = 2;
  layout_ = device.CreateBindingLayout(layout_desc);

  nrhi::ShaderDesc vs_desc;
  vs_desc.stage = nrhi::ShaderStage::kVertex;
  vs_desc.name = "ui_vs";
  vs_desc.hlsl_source = kUiShaderHlsl;
  vs_desc.entry_point = "VsMain";
  nrhi::ShaderDesc ps_desc = vs_desc;
  ps_desc.stage = nrhi::ShaderStage::kPixel;
  ps_desc.name = "ui_ps";
  ps_desc.entry_point = "PsMain";
  vs_ = device.CreateShader(vs_desc);
  ps_ = device.CreateShader(ps_desc);
  return layout_ && vs_ && ps_;
}

nrhi::Pipeline* UiPass::PipelineFor(nrhi::Device& device, const UiDraw& draw,
                                    bool stencil_target) {
  const PipelineKey key{draw.blend_enable ? draw.blend_control : 0,
                        draw.blend_enable,
                        draw.color_mask,
                        draw.depth_control,
                        draw.stencil_ref_mask & kStencilMaskBits,
                        stencil_target};
  auto it = pipelines_.find(key);
  if (it != pipelines_.end()) return it->second;

  static const nrhi::InputElementDesc kInput[] = {
      {"POSITION", 0, 0, nrhi::Format::kR32G32B32A32_FLOAT, offsetof(UiVertex, position)},
      {"TEXCOORD", 0, 1, nrhi::Format::kR32G32_FLOAT, offsetof(UiVertex, uv)},
      {"TEXCOORD", 1, 2, nrhi::Format::kR32G32_FLOAT, offsetof(UiVertex, second_uv)},
      {"COLOR", 0, 3, nrhi::Format::kR8G8B8A8_UNORM, offsetof(UiVertex, color)},
      {"COLOR", 1, 4, nrhi::Format::kR8G8B8A8_UNORM, offsetof(UiVertex, factors)},
  };
  nrhi::GraphicsPipelineDesc desc;
  desc.layout = layout_;
  desc.vs = vs_;
  desc.ps = ps_;
  desc.input_elements = kInput;
  desc.input_element_count = 5;
  desc.vertex_stride = sizeof(UiVertex);
  desc.rtv_format = nrhi::Format::kR10G10B10A2_UNORM;
  desc.blend = BlendFor(draw.blend_control, draw.blend_enable, draw.color_mask);
  if (stencil_target) {
    desc.depth = DepthFor(draw.depth_control, draw.stencil_ref_mask);
    desc.dsv_format = kStencilFormat;
  }
  nrhi::Pipeline* pipeline = device.CreateGraphicsPipeline(desc);
  pipelines_[key] = pipeline;
  return pipeline;
}

nrhi::Texture* UiPass::StencilTarget(nrhi::Device& device, uint32_t width, uint32_t height) {
  if (stencil_ && stencil_width_ == width && stencil_height_ == height) return stencil_;
  if (stencil_) device.DestroyDeferred(stencil_);
  nrhi::TextureDesc desc;
  desc.width = width;
  desc.height = height;
  desc.format = kStencilFormat;
  desc.usage = nrhi::kTextureUsageDepthStencil;
  desc.initial_state = nrhi::ResourceState::kDepthWrite;
  stencil_ = device.CreateTexture(desc);
  stencil_width_ = width;
  stencil_height_ = height;
  return stencil_;
}

nrhi::Buffer* UiPass::UploadVertices(nrhi::Device& device, const UiFrame& frame) {
  nrhi::BufferDesc desc;
  desc.size = frame.vertices.size() * sizeof(UiVertex);
  desc.heap = nrhi::HeapKind::kUpload;
  desc.bind_class = nrhi::BufferBindClass::kVertexIndex;
  nrhi::Buffer* buffer = device.CreateBuffer(desc);
  void* mapped = buffer ? device.Map(buffer) : nullptr;
  if (!mapped) {
    if (buffer) device.DestroyDeferred(buffer);
    return nullptr;
  }
  std::memcpy(mapped, frame.vertices.data(), desc.size);
  device.Unmap(buffer);
  return buffer;
}

void UiPass::Draw(const rex::gpu::NativeOutputContext& context, const UiFrame& frame) {
  nrhi::Device& device = *context.device;
  nrhi::Cmd& cmd = *context.cmd;
  if (frame.draws.empty()) {
    textures_.EndFrame(device);
    return;
  }

  // Upload textures first, outside the render target pass.
  textures_.CheckAhead();
  std::vector<nrhi::TextureView*> views(frame.draws.size());
  std::vector<nrhi::TextureView*> second_views(frame.draws.size());
  for (size_t i = 0; i < frame.draws.size(); ++i) {
    if (frame.draws[i].textured) {
      views[i] = textures_.Get(device, cmd, frame.draws[i].texture_fetch);
    }
    if (frame.draws[i].two_textures) {
      second_views[i] = textures_.Get(device, cmd, frame.draws[i].second_texture_fetch);
    }
  }
  textures_.FinishUploads();
  const bool uses_masks = std::any_of(frame.draws.begin(), frame.draws.end(),
                                      [](const UiDraw& draw) { return draw.depth_control != 0; });
  nrhi::Texture* stencil =
      uses_masks ? StencilTarget(device, context.guest_output_width, context.guest_output_height)
                 : nullptr;
  nrhi::Buffer* vertices = UploadVertices(device, frame);
  if (!vertices) return;

  nrhi::Texture* output = context.guest_output;
  cmd.Barrier(output, nrhi::ResourceState::kGuestOutput, nrhi::ResourceState::kRenderTarget);
  cmd.FlushBarriers();
  cmd.SetRenderTargets(output, stencil);
  nrhi::Rect scissor;
  scissor.right = int32_t(context.guest_output_width);
  scissor.bottom = int32_t(context.guest_output_height);
  cmd.SetScissor(scissor);
  cmd.SetBindingLayout(layout_);
  cmd.SetPrimitiveTopology(nrhi::PrimitiveTopology::kTriangleList);
  cmd.SetVertexBuffer(vertices, 0, uint32_t(frame.vertices.size() * sizeof(UiVertex)),
                      sizeof(UiVertex));

  // Untextured shapes ignore the texture, but one has to be bound.
  const auto any_view = std::find_if(views.begin(), views.end(),
                                     [](nrhi::TextureView* view) { return view != nullptr; });
  nrhi::TextureView* placeholder = any_view != views.end() ? *any_view : nullptr;

  // Captured viewports are in the game's frame pixels.
  const float scale_x = float(context.guest_output_width) / kGameFrameWidth;
  const float scale_y = float(context.guest_output_height) / kGameFrameHeight;
  for (size_t i = 0; i < frame.draws.size(); ++i) {
    const UiDraw& draw = frame.draws[i];
    if (stencil && draw.clear_stencil) cmd.ClearStencil(stencil, draw.clear_stencil_value);
    nrhi::Pipeline* pipeline = PipelineFor(device, draw, stencil != nullptr);
    nrhi::TextureView* view = draw.textured ? views[i] : placeholder;
    nrhi::TextureView* second_view = draw.two_textures ? second_views[i] : view;
    if (!view || !second_view || !pipeline) continue;

    nrhi::Viewport viewport;
    if (draw.viewport.width && draw.viewport.height) {
      viewport.x = draw.viewport.x * scale_x;
      viewport.y = draw.viewport.y * scale_y;
      viewport.width = draw.viewport.width * scale_x;
      viewport.height = draw.viewport.height * scale_y;
    } else {
      viewport.width = float(context.guest_output_width);
      viewport.height = float(context.guest_output_height);
    }

    DrawConstants constants;
    std::memcpy(constants.position_rows, draw.position_rows, sizeof(constants.position_rows));
    std::memcpy(constants.color_mul, draw.color_mul, sizeof(constants.color_mul));
    std::memcpy(constants.color_add, draw.color_add, sizeof(constants.color_add));
    constants.flags[0] = draw.shader == UiShader::kText ? 1.0f : 0.0f;
    constants.flags[1] = TextureWraps(draw.texture_fetch) ? 1.0f : 0.0f;
    constants.flags[2] = draw.multiply ? 1.0f : 0.0f;
    constants.flags[3] = !draw.two_textures                          ? 0.0f
                         : TextureWraps(draw.second_texture_fetch) ? 2.0f
                                                                   : 1.0f;

    cmd.SetPipeline(pipeline);
    if (stencil) cmd.SetStencilRef(uint8_t(draw.stencil_ref_mask));
    cmd.SetViewport(viewport);
    cmd.SetRootConstants(kParamConstants, kDrawConstantCount, &constants, 0);
    cmd.SetTexturePair(kParamTexture, view, second_view);
    cmd.Draw(draw.vertex_count, draw.first_vertex);
  }

  cmd.Barrier(output, nrhi::ResourceState::kRenderTarget, nrhi::ResourceState::kGuestOutput);
  cmd.FlushBarriers();
  device.DestroyDeferred(vertices);
  textures_.EndFrame(device);
}

}  // namespace moto::native

// Native renderer: the 3D frame pass. See scene_pass.h.

#include "native/scene_pass.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <rex/hash.h>
#include <rex/logging/log_category.h>
#include <rex/xenos/fetch.h>
#include <rex/xenos/texture.h>

#include "avatar/xe_compat.h"
#include "aspect_ratio.h"
#include "game_frame.h"
#include "native/gpu_state.h"
#include "native/graphics_settings.h"
#include "native/native.h"
#include "native/parallel.h"
#include "native/reflections.h"
#include "native/resolution.h"
#include "native/shadow_filter.h"
#include "native/release_queue.h"
#include "native/work_timer.h"

namespace moto::native {
namespace {

namespace nrhi = rex::gpu::nrhi;
namespace xenos = rex::xenos;

// Binding layout, matching XenosRecomp's HLSL (tools/xenos_recomp/shader_common.h):
// constant buffers b0-b2 in space4, one texture table per dimension in
// spaces 0-2, 15 samplers in space3, and guest memory (vertex fetch) as
// a raw buffer at t0 in space5.
constexpr uint32_t kParamVertexConstants = 0;
constexpr uint32_t kParamPixelConstants = 1;
constexpr uint32_t kParamSharedConstants = 2;
constexpr uint32_t kParamTextures2D = 3;
constexpr uint32_t kParamTextures3D = 4;
constexpr uint32_t kParamTexturesCube = 5;
constexpr uint32_t kParamGuestMemory = 6;  // vertex fetch reads (t0, space5)
constexpr uint32_t kParamSamplers = 7;
constexpr uint32_t kParamKeptStreams = 8;  // see UploadConstants (t1, space5)
constexpr uint32_t kParamEarlierConstants = 9;  // vertex, see motion_vectors.h (b3, space4)
constexpr uint32_t kTextureSlots = 16;        // pixel/vertex fetch constants 0-15
constexpr uint32_t kTextureSlots2D = 20;      // plus vertex texture fetch 16-19
constexpr uint32_t kSamplerAddressModes = 5;  // wrap, clamp, mirror, black border, white border
constexpr uint32_t kSamplerCount = 3 * kSamplerAddressModes;  // point, linear, anisotropic

// Per-draw constant data in the frame's upload buffer.
constexpr uint32_t kVertexConstantBytes = kVertexConstantCount * 4;
constexpr uint32_t kPixelConstantBytes = kPixelConstantCount * 4;
constexpr uint32_t kSharedConstantBytes = 1536;
constexpr uint32_t kDrawConstantBytes =
    kVertexConstantBytes + kPixelConstantBytes + kSharedConstantBytes;
static_assert(kVertexConstantBytes % nrhi::kBufferOffsetAlignment == 0);
static_assert(kPixelConstantBytes % nrhi::kBufferOffsetAlignment == 0);

// SharedConstants cbuffer (see shader_common.h): per fetch slot a 2D, 3D and
// cube table index and a sampler index, then the remaining globals.
struct SharedConstants {
  uint32_t texture_2d[16];
  uint32_t texture_3d[16];
  uint32_t texture_cube[16];
  uint32_t sampler[16];
  uint32_t booleans;
  uint32_t swapped_texcoords;
  float half_pixel_offset[2];
  float alpha_threshold;
  uint32_t alpha_to_mask;  // RB_COLORCONTROL bits 24-31: per-pixel coverage offsets
  float position_scale[2];
  uint32_t vertex_fetch[4][4];  // vertex texture fetch 16-19: 2D, 3D, cube, sampler
  uint32_t fetch_constants[32][6];  // all fetch constants (vertex fetch addresses)
  uint32_t stream_strides[kStreamCount];  // dwords, 0 = use the shader's own
  int32_t base_vertex;  // added to SV_VertexID, which leaves it out
  float pixel_scale[2];  // guest pixels per pixel, for shaders reading the pixel position
  uint32_t shadow_filter;  // ShadowFilter and the dots' place, see shadow_filter.h
  float sun_shadow_matrix[4][4];  // the ground's, see shadow_filter.h
  // For reflections: the camera's directions in the world, each with a fourth
  // value: projection x, projection y, and the most steps of a ray, negative while the
  // copied world has no sky yet.
  float reflection_right[4];
  float reflection_up[4];
  float reflection_ahead[4];
  float reflection_depth_to_meters[2];  // offset and scale, see DepthToMeters
  float reflection_size[2];             // of the copied world, in pixels
  uint32_t earlier_streams;  // bytes from the kept streams to those of the picture before
};
static_assert(sizeof(SharedConstants) <= kSharedConstantBytes);

constexpr uint32_t kResolveDepth = 4;  // SceneResolve::flags: from depth, not color

constexpr uint32_t kPrimitiveTriangleList = 4;
constexpr uint32_t kPrimitiveRectangleList = 8;

// Guest buffers larger than this are not real vertex/index data.
constexpr uint32_t kMaxGuestBufferBytes = 64u << 20;

xenos::TextureFetch ToFetch(const uint32_t fetch[6]) {
  xenos::TextureFetch f;
  std::memcpy(&f, fetch, sizeof(f));
  return f;
}

// Sampler index (filter * 5 + address) in the low bits and the fetch
// constant's LOD bias (signed, 1/32 steps) from bit 8, as SampleWith in
// shader_common.h expects. lod_bias is added to the texture's own.
uint32_t SamplerIndex(const uint32_t fetch[6], int32_t lod_bias) {
  const xenos::TextureFetch f = ToFetch(fetch);
  const bool min_mag_linear = f.min_filter == xenos::TextureFilter::kLinear &&
                              f.mag_filter == xenos::TextureFilter::kLinear;
  const bool has_mips = f.mip_max_level > f.mip_min_level;
  const bool mip_filtered =
      f.mip_filter == xenos::TextureFilter::kPoint || f.mip_filter == xenos::TextureFilter::kLinear;
  uint32_t filter = f.min_filter == xenos::TextureFilter::kPoint &&
                            f.mag_filter == xenos::TextureFilter::kPoint
                        ? 0
                        : 1;
  if (min_mag_linear && has_mips && mip_filtered) filter = 2;
  uint32_t address = 1;  // clamp
  if (f.clamp_x == xenos::ClampMode::kRepeat) address = 0;
  if (f.clamp_x == xenos::ClampMode::kMirroredRepeat) address = 2;
  // Outside the sun's shadow map the border decides between light and shadow.
  if (f.clamp_x == xenos::ClampMode::kClampToBorder) {
    address = f.border_color == xenos::BorderColor::k_ABGR_White ? 4 : 3;
  }
  return (filter * kSamplerAddressModes + address) | uint32_t(int32_t(f.lod_bias) + lod_bias) << 8;
}

const uint8_t* PhysicalPointer(uint32_t address) {
  return xe::guest_address_space().TranslatePhysical<const uint8_t*>(address);
}

void SetReflectionConstants(SharedConstants& shared, const SceneCamera& camera,
                            const nrhi::Texture& world, float steps, bool has_sky) {
  for (int i = 0; i < 3; ++i) {
    shared.reflection_right[i] = camera.world[i];
    shared.reflection_up[i] = camera.world[4 + i];
    shared.reflection_ahead[i] = -camera.world[8 + i];
  }
  shared.reflection_right[3] = camera.projection[0];
  shared.reflection_up[3] = camera.projection[5];
  shared.reflection_ahead[3] = has_sky ? steps : -steps;
  const DepthToMeters to_meters = DepthToMetersFor(camera.projection);
  shared.reflection_depth_to_meters[0] = to_meters.offset;
  shared.reflection_depth_to_meters[1] = to_meters.scale;
  shared.reflection_size[0] = float(world.width());
  shared.reflection_size[1] = float(world.height());
}

}  // namespace

// One table of samplers per anisotropic filtering choice, made on first use.
nrhi::SamplerTable* ScenePass::SamplersFor(nrhi::Device& device, uint32_t anisotropy) {
  const auto existing = sampler_tables_.find(anisotropy);
  if (existing != sampler_tables_.end()) return existing->second;

  constexpr nrhi::Filter kFilters[] = {nrhi::Filter::kPoint, nrhi::Filter::kLinear,
                                       nrhi::Filter::kAnisotropic};
  constexpr nrhi::AddressMode kModes[] = {
      nrhi::AddressMode::kWrap, nrhi::AddressMode::kClamp, nrhi::AddressMode::kMirror,
      nrhi::AddressMode::kBorderBlack, nrhi::AddressMode::kBorderWhite};
  static_assert(std::size(kFilters) * std::size(kModes) == kSamplerCount);
  static_assert(std::size(kModes) == kSamplerAddressModes);
  std::array<nrhi::StaticSamplerDesc, kSamplerCount> samplers;
  for (uint32_t i = 0; i < kSamplerCount; ++i) {
    samplers[i].filter = kFilters[i / kSamplerAddressModes];
    samplers[i].address = kModes[i % kSamplerAddressModes];
    if (samplers[i].filter == nrhi::Filter::kAnisotropic) samplers[i].max_anisotropy = anisotropy;
  }
  return sampler_tables_[anisotropy] = device.CreateSamplerTable(samplers.data(), kSamplerCount);
}

void ScenePass::UpdateFiltering(nrhi::Device& device) {
  const uint32_t anisotropy = AnisotropicFiltering();
  if (anisotropy == anisotropy_) return;
  nrhi::SamplerTable* samplers = SamplersFor(device, anisotropy);
  if (!samplers) return;
  REXLOG_INFO("Native renderer: anisotropic filtering {}x", anisotropy);
  anisotropy_ = anisotropy;
  samplers_ = samplers;
}

bool ScenePass::Init(nrhi::Device& device) {
  if (!resolved_textures_.Init(device)) {
    REXLOG_WARN("Native renderer: resolved texture bridge unavailable");
  }
  nrhi::BindingLayoutDesc desc;
  const uint32_t constant_registers[] = {0, 1, 2};
  for (uint32_t i = 0; i < 3; ++i) {
    desc.params[i].kind = nrhi::BindingParamKind::kConstantBuffer;
    desc.params[i].shader_register = constant_registers[i];
    desc.params[i].register_space = 4;
  }
  const uint32_t table_sizes[] = {kTextureSlots2D, kTextureSlots, kTextureSlots};
  for (uint32_t i = 0; i < 3; ++i) {
    nrhi::BindingParamDesc& table = desc.params[kParamTextures2D + i];
    table.kind = nrhi::BindingParamKind::kTextureTable;
    table.count = table_sizes[i];
    table.register_space = i;
  }
  desc.params[kParamGuestMemory].kind = nrhi::BindingParamKind::kBufferSrv;
  desc.params[kParamGuestMemory].register_space = 5;
  desc.params[kParamSamplers].kind = nrhi::BindingParamKind::kSamplerTable;
  desc.params[kParamSamplers].count = kSamplerCount;
  desc.params[kParamSamplers].register_space = 3;
  desc.params[kParamKeptStreams].kind = nrhi::BindingParamKind::kBufferSrv;
  desc.params[kParamKeptStreams].shader_register = 1;
  desc.params[kParamKeptStreams].register_space = 5;
  desc.params[kParamEarlierConstants].kind = nrhi::BindingParamKind::kConstantBuffer;
  desc.params[kParamEarlierConstants].shader_register = 3;
  desc.params[kParamEarlierConstants].register_space = 4;
  desc.param_count = 10;
  layout_ = device.CreateBindingLayout(desc);
  UpdateFiltering(device);

  // 1x1 white textures for unbound slots of each table.
  const nrhi::TextureKind kinds[] = {nrhi::TextureKind::k2D, nrhi::TextureKind::k3D,
                                     nrhi::TextureKind::kCube};
  const nrhi::ViewDimension dims[] = {nrhi::ViewDimension::k2D, nrhi::ViewDimension::k3D,
                                      nrhi::ViewDimension::kCube};
  for (int i = 0; i < 3; ++i) {
    nrhi::TextureDesc texture;
    texture.kind = kinds[i];
    texture.format = nrhi::Format::kR8G8B8A8_UNORM;
    white_[i] = device.CreateTexture(texture);
    nrhi::TextureViewDesc view;
    view.dimension = dims[i];
    white_views_[i] = white_[i] ? device.CreateTextureView(white_[i], view) : nullptr;
    if (!white_views_[i]) return false;
  }
  std::vector<uint8_t> dxil;
  if (CompileRectangleShader(dxil)) {
    nrhi::ShaderDesc gs;
    gs.stage = nrhi::ShaderStage::kGeometry;
    gs.name = "rectangle_gs";
    gs.bytecode = dxil.data();
    gs.bytecode_size = dxil.size();
    rectangle_gs_ = device.CreateShader(gs);
  }
  if (!rectangle_gs_) REXLOG_WARN("Native renderer: rectangle lists unavailable");
  if (CompilePixelShader("motion vector", kMovingPixelShader, dxil)) {
    nrhi::ShaderDesc ps;
    ps.stage = nrhi::ShaderStage::kPixel;
    ps.name = "motion_vector_ps";
    ps.bytecode = dxil.data();
    ps.bytecode_size = dxil.size();
    moving_ps_ = device.CreateShader(ps);
  }
  if (!motion_.Init(device) || !moving_ps_) {
    REXLOG_WARN("Native renderer: motion vectors unavailable");
  }
  if (!taa_.Init(device)) REXLOG_WARN("Native renderer: TAA unavailable");
  if (fsr1_.Init(device)) {
    SetUpscalingAvailable(Upscaling::kFsr1);
  } else {
    REXLOG_WARN("Native renderer: FSR1 unavailable");
  }
  if (upscale_depth_.Init(device)) {
    if (fsr3_.Init(device)) {
      SetUpscalingAvailable(Upscaling::kFsr3);
    } else {
      REXLOG_WARN("Native renderer: FSR 3 unavailable");
    }
    if (dlss_.Init(device)) SetUpscalingAvailable(Upscaling::kDlss);
  }
  if (!sharpen_.Init(device)) REXLOG_WARN("Native renderer: sharpening unavailable");
  if (!ground_copy_.Init(device)) return false;
  if (!ssao_.Init(device)) REXLOG_WARN("Native renderer: SSAO unavailable");
  if (!hbao_plus_.Init(device)) REXLOG_WARN("Native renderer: HBAO+ unavailable");
  return layout_ && samplers_ && InitCopy(device);
}

bool ScenePass::InitCopy(nrhi::Device& device) {
  static constexpr const char* kCopyHlsl = R"(
Texture2D g_Source : register(t0);
SamplerState g_Linear : register(s0);
void VsMain(uint id : SV_VertexID, out float4 position : SV_Position, out float2 uv : TEXCOORD0) {
  uv = float2((id << 1) & 2, id & 2);
  position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}
float4 SamePixelsMain(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  return g_Source.Load(int3(position.xy, 0));
}
float2 SourceSize() {
  float2 size;
  g_Source.GetDimensions(size.x, size.y);
  return size;
}
float4 PickPixelsMain(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  return g_Source.Load(int3(uv * SourceSize(), 0));
}
// Averages the source over one output pixel. Linear filtering covers two
// source pixels per axis, so larger footprints take several samples.
float4 SampleArea(float2 uv) {
  float2 footprint = float2(ddx(uv.x), ddy(uv.y));
  int2 taps = clamp(int2(ceil(abs(footprint) * SourceSize() * 0.5 - 0.01)), 1, 4);
  float4 sum = 0.0;
  for (int y = 0; y < taps.y; ++y) {
    for (int x = 0; x < taps.x; ++x) {
      float2 offset = (float2(x, y) + 0.5) / float2(taps) - 0.5;
      sum += g_Source.SampleLevel(g_Linear, uv + offset * footprint, 0.0);
    }
  }
  return sum / float(taps.x * taps.y);
}
float4 ResizeMain(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  return SampleArea(uv);
}
// The final image resized to the output, opaque, through the guest's
// gamma ramp (256 entries in t1), as the emulated presenter does: each
// channel picks the entry at its 8-bit value.
Texture2D g_Ramp : register(t1);
float4 PresentMain(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  float3 color = SampleArea(uv).rgb;
  uint3 index = uint3(round(saturate(color) * 255.0));
  return float4(g_Ramp.Load(int3(index.r, 0, 0)).r, g_Ramp.Load(int3(index.g, 0, 0)).g,
                g_Ramp.Load(int3(index.b, 0, 0)).b, 1.0);
}
)";
  nrhi::BindingLayoutDesc desc;
  desc.params[0].kind = nrhi::BindingParamKind::kTextureTable;
  desc.params[0].shader_register = 0;
  desc.params[0].count = 2;  // source, gamma ramp (present only)
  desc.params[0].visibility = nrhi::Visibility::kPixel;
  desc.param_count = 1;
  desc.static_samplers[0] = {0, nrhi::Filter::kLinear, nrhi::AddressMode::kClamp, 1};
  desc.static_sampler_count = 1;
  desc.allow_input_layout = false;
  copy_layout_ = device.CreateBindingLayout(desc);

  nrhi::ShaderDesc vs;
  vs.stage = nrhi::ShaderStage::kVertex;
  vs.name = "scene_copy_vs";
  vs.hlsl_source = kCopyHlsl;
  vs.entry_point = "VsMain";
  copy_vs_ = device.CreateShader(vs);
  // In CopyKind order.
  constexpr const char* kEntryPoints[] = {"SamePixelsMain", "ResizeMain", "PickPixelsMain",
                                          "PresentMain"};
  static_assert(std::size(kEntryPoints) == size_t(CopyKind::kCount));
  for (size_t kind = 0; kind < copy_ps_.size(); ++kind) {
    nrhi::ShaderDesc ps = vs;
    ps.stage = nrhi::ShaderStage::kPixel;
    ps.name = kEntryPoints[kind];
    ps.entry_point = kEntryPoints[kind];
    copy_ps_[kind] = device.CreateShader(ps);
    if (!copy_ps_[kind]) return false;
  }
  return copy_layout_ && copy_vs_;
}

uint64_t ScenePass::WithMicrocode(uint64_t hash, const uint32_t* ucode, uint32_t dwords,
                                  uint64_t ucode_hash) {
  const uint64_t key = hash ^ (ucode_hash * 0x9E3779B97F4A7C15ull);
  if (auto it = microcode_variants_.find(key); it != microcode_variants_.end()) return it->second;
  uint64_t result = hash;
  auto base = containers_.find(hash);
  const size_t ucode_bytes = size_t(dwords) * 4;
  // Longer code would run over the header in front of it: it belongs to another shader.
  if (base != containers_.end() && ucode_bytes <= MicrocodeBytes(base->second)) {
    // A container is the virtual header followed by the big-endian microcode.
    ShaderContainer variant = base->second;
    uint8_t* physical = variant.bytes.data() + variant.bytes.size() - ucode_bytes;
    for (uint32_t i = 0; i < dwords; ++i) {
      const uint32_t value = std::byteswap(ucode[i]);
      std::memcpy(physical + i * 4, &value, 4);
    }
    variant.hash = rex::HashXXH3(std::span<const uint8_t>(variant.bytes));
    if (variant.hash != hash) {
      result = variant.hash;
      containers_.emplace(result, std::move(variant));
    }
  }
  microcode_variants_.emplace(key, result);
  return result;
}

nrhi::Shader* ScenePass::ShaderFor(nrhi::Device& device, uint64_t hash,
                                   uint32_t spec_constants) {
  const uint64_t key = hash ^ (uint64_t(spec_constants) << 56);
  auto it = shaders_.find(key);
  if (it != shaders_.end()) return it->second;
  const WorkTimer timer(Work::kShaders);

  nrhi::Shader* shader = nullptr;
  auto container = containers_.find(hash);
  std::vector<uint8_t> dxil;
  const auto start = std::chrono::steady_clock::now();
  if (container != containers_.end() &&
      TranslateShader(container->second, spec_constants, dxil)) {
    nrhi::ShaderDesc desc;
    desc.stage = container->second.is_pixel ? nrhi::ShaderStage::kPixel
                                            : nrhi::ShaderStage::kVertex;
    desc.name = "xenos";
    desc.bytecode = dxil.data();
    desc.bytecode_size = dxil.size();
    shader = device.CreateShader(desc);
  }
  // The frame waits for this, so slow ones show as a stutter.
  const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - start).count();
  constexpr int kSlow = 20;
  if (milliseconds >= kSlow) {
    REXLOG_INFO("Native scene: shader {:016X} options {} took {} ms", hash, spec_constants,
                milliseconds);
  }
  shaders_.emplace(key, shader);  // failures are cached too, logged once
  return shader;
}

// RB_DEPTHCONTROL: only where the draw's own surface is what the picture shows,
// changing no depth.
constexpr uint32_t kDepthTestEnable = 1u << 1, kDepthWrite = 1u << 2, kDepthFuncEqual = 2u << 4;
constexpr uint32_t kDepthOnlySameSurface = kDepthTestEnable | kDepthFuncEqual;

// PA_SU_SC_MODE_CNTL.
constexpr uint32_t kCullFront = 1;
constexpr uint32_t kCullBack = 2;
constexpr uint32_t kFrontClockwise = 4;
constexpr uint32_t kCullBits = kCullFront | kCullBack | kFrontClockwise;

static nrhi::CullMode CullModeFor(uint32_t mode_control) {
  if (mode_control & kCullFront) return nrhi::CullMode::kFront;
  return (mode_control & kCullBack) ? nrhi::CullMode::kBack : nrhi::CullMode::kNone;
}

// Vertex shaders fetch their inputs from guest memory themselves, so a
// pipeline depends on the shaders and the render state (no input layout).
// RB_COLORCONTROL alpha test. The translated shaders discard below
// g_AlphaThreshold (clip(oC0.w - threshold)), which covers greater and
// greater-or-equal, the functions alpha-tested materials use; others are
// logged once and drawn untested.
constexpr uint32_t kAlphaTestEnable = 1u << 3;
constexpr uint32_t kAlphaFuncNever = 0, kAlphaFuncGreater = 4, kAlphaFuncGreaterEqual = 6,
                   kAlphaFuncAlways = 7;

constexpr uint32_t kAlphaToMaskEnable = 1u << 4;

static uint32_t PixelSpecFor(const SceneDraw& draw) {
  const uint32_t spec = (draw.color_control & kAlphaToMaskEnable) ? kSpecAlphaToMask : 0;
  if (!(draw.color_control & kAlphaTestEnable)) return spec;
  const uint32_t func = draw.color_control & 7;
  if (func == kAlphaFuncGreater || func == kAlphaFuncGreaterEqual) return spec | kSpecAlphaTest;
  if (func != kAlphaFuncAlways && func != kAlphaFuncNever) {
    static bool warned = false;
    if (!warned) REXLOG_WARN("Native scene: alpha test function {} not handled", func);
    warned = true;
  }
  return spec;
}

// SMAA's three passes: mark the edges to smooth, work out how, and draw the smoothed
// picture. The game does this to the picture and to the half-size smoke.
constexpr uint64_t kSmaaBlendPixelShader = 0x9B1B10E9450246EE;
bool IsSmaaPixelShader(uint64_t shader) {
  return shader == 0x86729ADB47B6E1F1 || shader == 0x4D868E212960015A ||
         shader == kSmaaBlendPixelShader;
}

// The invisible rectangle that tells how much of the sea can be seen (see sea.cpp).
constexpr uint64_t kSeaTestPixelShader = 0xF8E5DEBCE97717D0;

// The two steps of the blurred shadow map. The first reads the sun's shadow map from slot 0.
constexpr uint64_t kShadowBlurPixelShader = 0x2D513EB886C583D1;
constexpr uint64_t kShadowBlurPixelShader2 = 0xF86FBE508FE4CA37;

nrhi::Pipeline* ScenePass::PipelineFor(nrhi::Device& device, const SceneDraw& draw,
                                       bool depth_target, nrhi::Format color_format,
                                       uint32_t pixel_spec, uint32_t depth_control) {
  // Finding reflections stores all of the result. Showing them on solid things adds the
  // color, as far as the thing has faded in.
  constexpr uint32_t kAdd = 0x01010101, kAddByAlpha = 0x01010106;  // RB_BLENDCONTROL
  const bool stores = pixel_spec & kSpecFindReflections;
  const bool adds = (pixel_spec & (kSpecReflections | kSpecFoundReflections)) &&
                    AddsReflections(draw.pixel_shader);
  const bool blends = adds || (draw.blend_enable && !stores);
  const uint32_t blend_control =
      !adds ? draw.blend_control : draw.blend_enable ? kAddByAlpha : kAdd;
  const uint32_t color_mask = stores ? 0xF : adds ? draw.color_mask & 0x7 : draw.color_mask;
  const PipelineKey key{draw.vertex_shader,
                        draw.pixel_shader,
                        blends ? blend_control : 0,
                        blends,
                        color_mask,
                        depth_target ? depth_control & (kDepthBits | kStencilBits) : 0,
                        depth_target ? draw.stencil_ref_mask & kStencilMaskBits : 0,
                        draw.generated_primitive == kPrimitiveRectangleList,
                        depth_target,
                        draw.mode_control & kCullBits,
                        color_format,
                        pixel_spec,
                        depth_target ? draw.depth_bias : 0,
                        depth_target ? draw.depth_bias_slope_scaled : 0.0f};
  auto it = pipelines_.find(key);
  if (it != pipelines_.end()) return it->second;

  nrhi::Pipeline* pipeline = nullptr;
  nrhi::Shader* vs = ShaderFor(device, draw.vertex_shader, 0);
  // Depth-only draws have no pixel shader.
  nrhi::Shader* ps =
      draw.pixel_shader ? ShaderFor(device, draw.pixel_shader, key.pixel_spec) : nullptr;
  if (vs && (ps || !draw.pixel_shader) && (!key.rectangle || rectangle_gs_)) {
    nrhi::GraphicsPipelineDesc desc;
    desc.layout = layout_;
    desc.vs = vs;
    desc.ps = ps;
    if (key.rectangle) desc.gs = rectangle_gs_;
    if (depth_target) {
      desc.depth = DepthFor(depth_control, draw.stencil_ref_mask);
    }
    desc.blend = BlendFor(key.blend_control, key.blend_enable, key.color_mask);
    // Rectangles come out of the geometry shader with their own winding and
    // aren't culled.
    const uint32_t cull = key.rectangle ? 0 : key.cull;
    desc.cull = CullModeFor(cull);
    desc.front_counter_clockwise = (cull & kFrontClockwise) == 0;
    desc.depth_bias = key.depth_bias;
    desc.depth_bias_slope_scaled = key.depth_bias_slope_scaled;
    desc.rtv_format = color_format;
    desc.dsv_format = depth_target ? kDepthFormat : nrhi::Format::kUnknown;
    const WorkTimer timer(Work::kPipelines);
    pipeline = device.CreateGraphicsPipeline(desc);
  }
  if (!pipeline) {
    REXLOG_INFO("Native scene: no pipeline for vs {:016X} ps {:016X}", draw.vertex_shader,
                draw.pixel_shader);
  }
  pipelines_.emplace(key, pipeline);
  return pipeline;
}

IndexMemory::Piece ScenePass::GuestIndicesFor(nrhi::Device& device, uint32_t address,
                                               uint32_t size, uint32_t endian) {
  const uint8_t* guest = PhysicalPointer(address);
  if (!guest || !size || size > kMaxGuestBufferBytes) return {};
  const uint64_t key = (uint64_t(address) << 32) ^ (uint64_t(size) << 2) ^ endian;
  GuestIndices& entry = guest_indices_[key];
  entry.last_used_frame = frame_;
  if (entry.last_used_chunk == chunk_) return entry.piece;
  entry.last_used_chunk = chunk_;

  // Copied again when the game rewrote the memory (dynamic buffers).
  const uint64_t content_hash = rex::HashXXH3(std::span<const uint8_t>(guest, size));
  if (entry.piece.buffer && entry.content_hash == content_hash) return entry.piece;
  const WorkTimer timer(Work::kBuffers);
  index_memory_.Free(entry.piece);
  entry.piece = index_memory_.Allocate(device, size);
  if (!entry.piece.buffer) return {};
  xenos::CopySwapBlock(xenos::Endian(endian), entry.piece.memory, guest, size);
  entry.content_hash = content_hash;
  return entry.piece;
}

// Triangle indices for a non-indexed draw of vertex_count vertices:
//   list (4):  0 1 2 3 ...
//   rectangle list (8): the same, three corners per rectangle; a geometry
//              shader adds the fourth
//   strip (6): triangle k uses k, k+1, k+2, odd ones as k+1, k, k+2 so
//              every triangle keeps the strip's winding (for culling)
//   quad list (13): quad q is 4q 4q+1 4q+2 and 4q 4q+2 4q+3
nrhi::Buffer* ScenePass::GeneratedIndicesFor(nrhi::Device& device, uint32_t primitive,
                                             uint32_t vertex_count, uint32_t& index_count) {
  if (primitive == kPrimitiveRectangleList) primitive = kPrimitiveTriangleList;
  switch (primitive) {
    case 4: index_count = vertex_count / 3 * 3; break;
    case 6: index_count = vertex_count >= 3 ? (vertex_count - 2) * 3 : 0; break;
    case 13: index_count = vertex_count / 4 * 6; break;
    default: index_count = 0; break;
  }
  if (!index_count) return nullptr;

  GeneratedIndices& entry = generated_indices_[primitive];
  if (vertex_count <= entry.vertex_capacity) return entry.buffer;

  // Grow to the next power of two; draws already recorded keep the old
  // buffer alive until the GPU is done with it.
  uint32_t capacity = 1024;
  while (capacity < vertex_count) capacity *= 2;
  uint32_t capacity_indices = 0;
  switch (primitive) {
    case 4: capacity_indices = capacity; break;
    case 6: capacity_indices = (capacity - 2) * 3; break;
    case 13: capacity_indices = capacity / 4 * 6; break;
  }
  nrhi::BufferDesc desc;
  desc.size = uint64_t(capacity_indices) * 4;
  desc.heap = nrhi::HeapKind::kUpload;
  desc.bind_class = nrhi::BufferBindClass::kVertexIndex;
  nrhi::Buffer* buffer = device.CreateBuffer(desc);
  auto* indices = buffer ? static_cast<uint32_t*>(device.Map(buffer)) : nullptr;
  if (!indices) {
    if (buffer) device.DestroyDeferred(buffer);
    return nullptr;
  }
  for (uint32_t i = 0; i < capacity_indices; ++i) {
    switch (primitive) {
      case 4: indices[i] = i; break;
      case 6: {
        static constexpr uint32_t kEven[3] = {0, 1, 2}, kOdd[3] = {1, 0, 2};
        const uint32_t triangle = i / 3;
        indices[i] = triangle + (triangle & 1 ? kOdd : kEven)[i % 3];
        break;
      }
      case 13: {
        static constexpr uint32_t kQuad[6] = {0, 1, 2, 0, 2, 3};
        indices[i] = i / 6 * 4 + kQuad[i % 6];
        break;
      }
    }
  }
  device.Unmap(buffer);
  ReleaseLater(entry.buffer);
  entry.buffer = buffer;
  entry.vertex_capacity = capacity;
  return buffer;
}

void ScenePass::EnsureFallbacks(nrhi::Device& device, nrhi::Cmd& cmd) {
  if (!white_uploaded_) {
    // Fill the 1x1 fallbacks (cube: all six faces) with white.
    nrhi::BufferDesc desc;
    desc.size = nrhi::kRowPitchAlignment;
    desc.heap = nrhi::HeapKind::kUpload;
    desc.bind_class = nrhi::BufferBindClass::kCopySrc;
    nrhi::Buffer* staging = device.CreateBuffer(desc);
    void* mapped = staging ? device.Map(staging) : nullptr;
    if (!mapped) return;
    std::memset(mapped, 0xFF, nrhi::kRowPitchAlignment);
    device.Unmap(staging);
    for (int i = 0; i < 3; ++i) {
      const uint32_t slices = i == 2 ? 6 : 1;
      for (uint32_t slice = 0; slice < slices; ++slice) {
        cmd.CopyBufferToTexture(white_[i], 0, slice, staging, 0, nrhi::kRowPitchAlignment, 1, 1,
                                1);
      }
      cmd.Barrier(white_[i], nrhi::ResourceState::kCopyDest,
                  nrhi::ResourceState::kPixelShaderResource);
    }
    device.DestroyDeferred(staging);
    white_uploaded_ = true;
  }

}

// Two kinds of shader get the size of a pixel, as a fraction of the image, in
// constant 0 (a stage's constants start at `constants`):
//   SMAA, in x and y: becomes the size of a scaled pixel.
//   The glow's blur, in z and w, as the unit of its radius: adjusted for the
//   screen's shape, so that the glow stays round.
void ScenePass::AdaptConstants(const ShaderContainer* shader, float* constants,
                               const Scale& scale) const {
  if (!shader) return;
  if (shader->takes_pixel_size) {
    constants[0] /= scale.x;
    constants[1] /= scale.y;
  }
  if (shader->blurs_screen) {
    constants[2] /= shape_.x;
    constants[3] /= shape_.y;
  }
}

void ScenePass::KeepShaders(std::vector<ShaderContainer>& shaders) {
  // By the names in the shader's constant table.
  const auto uses = [](const ShaderContainer& shader, std::string_view constant) {
    return std::search(shader.bytes.begin(), shader.bytes.end(), constant.begin(),
                       constant.end()) != shader.bytes.end();
  };
  for (ShaderContainer& shader : shaders) {
    shader.takes_pixel_size = uses(shader, "SMAA_PIXEL_SIZE");
    shader.blurs_screen = uses(shader, "PixelKernelH") || uses(shader, "PixelKernelV");
    shader.constant_registers = CountConstantRegisters(shader);
    shader.texture_slots = FindTextureSlots(shader);
    if (!shader.is_pixel) {
      shader.model_matrix = FindConstant(shader, "ModelMatrix");
      if (shader.model_matrix < 0) {  // rocks whose foot blends into the sand
        shader.model_matrix = FindConstant(shader, "AssetModelMatrix");
      }
      shader.screen_matrix = FindConstant(shader, "ModelViewProjectionMatrix");
      shader.projection = shader.screen_matrix >= 0 ? shader.screen_matrix
                                                    : FindConstant(shader, "ProjectionMatrix");
      shader.ground_tile = FindConstant(shader, "BatchNodePose");
      shader.shadow_matrices = FindConstant(shader, "DetailShadowProjMatrices");
      shader.pose_row = FindConstant(shader, "AtlasConfigRegister");
      constexpr std::pair<const char*, int> kBending[] = {  // and how many registers
          {"WindParamsSlow", 3}, {"WindParamsMid", 3},   {"WindParamsFast", 3},
          {"AnimationMatrix", 3}, {"VibrationAmount", 1}, {"MorphValue", 1}};
      for (const auto& [name, registers] : kBending) {
        const int first = FindConstant(shader, name);
        for (int i = 0; first >= 0 && i < registers; ++i) shader.bending.push_back(first + i);
      }
    }
    const uint64_t hash = shader.hash;
    containers_.emplace(hash, std::move(shader));
  }
  shaders.clear();
}

// A surface's size doesn't bound what the game draws into it: render memory
// is one block, and some post passes draw and resolve 640x360 through a
// "640x184" surface. So every native surface covers at least the full frame.
// Native format for a Xenos color render target format: the same storage
// where D3D12 has it, so values clamp and round as on the console (the
// tone map relies on its 10-bit unorm target clamping at 1).
static nrhi::Format ColorTargetFormat(uint32_t xenos_format) {
  switch (xenos::ColorRenderTargetFormat(xenos_format)) {
    case xenos::ColorRenderTargetFormat::k_8_8_8_8:
    case xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA:
      return nrhi::Format::kR8G8B8A8_UNORM;
    case xenos::ColorRenderTargetFormat::k_2_10_10_10:
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_AS_10_10_10_10:
      return nrhi::Format::kR10G10B10A2_UNORM;
    case xenos::ColorRenderTargetFormat::k_32_FLOAT:
      return nrhi::Format::kR32_FLOAT;
    default:  // 7e3 float, 16-bit fixed and float: half floats hold their range
      return nrhi::Format::kR16G16B16A16_FLOAT;
  }
}

// Color surfaces are kept per format too: one EDRAM range viewed in another
// format would need converting, not seen yet. At 1x all passes share a
// surface's texture, as they do its EDRAM; at other scales fixed-size passes
// have their own. The shadow map always has its own.
constexpr uint32_t kPassSizeShift = 62;  // the key's top bits hold the PassSize

uint64_t ScenePass::SurfaceKey(uint32_t edram, bool depth, nrhi::Format format,
                               PassSize pass) const {
  const uint64_t key = depth ? edram : uint64_t(edram) | uint64_t(format) << 32;
  if (pass == PassSize::kScreen && scale_ == Scale()) pass = PassSize::kGame;
  return key | uint64_t(pass) << kPassSizeShift;
}

ScenePass::Surface* ScenePass::SurfaceFor(nrhi::Device& device, uint32_t edram,
                                          uint32_t surface_width, uint32_t surface_height,
                                          bool depth, nrhi::Format format, PassSize pass) {
  const Scale scale = ScaleOf(pass);
  Surface& entry = (depth ? depth_surfaces_
                          : color_surfaces_)[SurfaceKey(edram, depth, format, pass)];
  const bool shadow = pass == PassSize::kShadow;
  const uint32_t least_width = shadow ? kGameShadowMapSize : kGameFrameWidth;
  const uint32_t least_height = shadow ? kGameShadowMapSize : kGameFrameHeight;
  // Grows only: surfaces sharing EDRAM may differ in height.
  const uint32_t width = std::max({surface_width, least_width, entry.guest_width});
  const uint32_t height = std::max({surface_height, least_height, entry.guest_height});
  if (entry.texture && entry.guest_width == width && entry.guest_height == height) return &entry;
  constexpr uint32_t kMaxGuestSize = 4096;
  if (width > kMaxGuestSize || height > kMaxGuestSize) return nullptr;
  ReleaseLater(entry.view);
  ReleaseLater(entry.swapped_view);
  ReleaseLater(entry.texture);
  entry = Surface();
  nrhi::TextureDesc desc;
  desc.width = ScaledSize(width, scale.x);
  desc.height = ScaledSize(height, scale.y);
  if (depth) {
    desc.format = kDepthFormat;
    desc.usage = nrhi::kTextureUsageDepthStencil;
    desc.initial_state = nrhi::ResourceState::kDepthWrite;
  } else {
    desc.format = format;
    desc.usage = nrhi::kTextureUsageRenderTarget;
    desc.initial_state = nrhi::ResourceState::kRenderTarget;
  }
  entry.texture = device.CreateTexture(desc);
  if (!entry.texture) return nullptr;
  entry.view = device.CreateTextureView(entry.texture, nrhi::TextureViewDesc{});
  if (!depth) {
    nrhi::TextureViewDesc swapped;
    if (format != nrhi::Format::kR32_FLOAT) {  // one channel: nothing to exchange
      swapped.swizzle[0] = nrhi::Swizzle::kZ;
      swapped.swizzle[2] = nrhi::Swizzle::kX;
    }
    entry.swapped_view = device.CreateTextureView(entry.texture, swapped);
  }
  entry.guest_width = width;
  entry.guest_height = height;
  return &entry;
}

ScenePass::Target ScenePass::TargetFor(nrhi::Device& device, const SceneTarget& target,
                                       PassSize pass) {
  Target bound;
  bound.color = SurfaceFor(device, target.edram, target.width, target.height, false,
                           ColorTargetFormat(target.color_format), pass);
  if (target.depth_surface) {
    bound.depth = SurfaceFor(device, target.depth_edram, target.depth_width, target.depth_height,
                             true, kDepthFormat, pass);
  }
  return bound;
}

void ScenePass::DrawAmbientOcclusion(nrhi::Device& device, nrhi::Cmd& cmd, const Target& target,
                                     const SceneChunk& chunk) {
  OcclusionScene scene;
  scene.color = target.color->texture;
  scene.depth = target.depth->texture;
  scene.depth_view = target.depth->view;
  scene.width = ScaledSize(kGameFrameWidth, scale_.x);
  scene.height = ScaledSize(kGameFrameHeight, scale_.y);
  scene.projection = chunk.camera.projection;
  nrhi::Texture* result;
  if (CurrentAmbientOcclusion() == AmbientOcclusion::kHbaoPlus) {
    hbao_plus_.Draw(device, cmd, scene, AmbientOcclusionIntensity());
    result = hbao_plus_.Result();
  } else {
    ssao_.Draw(device, cmd, scene, AmbientOcclusionIntensity());
    result = ssao_.Result();
  }
}

void ScenePass::CopyWorldColor(nrhi::Device& device, nrhi::Cmd& cmd, const Target& target) {
  CopySurface(device, cmd, *target.color, nrhi::ResourceState::kRenderTarget, world_color_);
}

void ScenePass::CopyWorldDepth(nrhi::Device& device, nrhi::Cmd& cmd, const Target& target) {
  CopySurface(device, cmd, *target.depth, nrhi::ResourceState::kDepthWrite, world_depth_);
}

void ScenePass::CopySurface(nrhi::Device& device, nrhi::Cmd& cmd, const Surface& from,
                            nrhi::ResourceState from_state, const EffectImage& to) {
  cmd.Barrier(from.texture, from_state, nrhi::ResourceState::kPixelShaderResource);
  cmd.Barrier(to.texture, nrhi::ResourceState::kPixelShaderResource,
              nrhi::ResourceState::kRenderTarget);
  cmd.FlushBarriers();
  cmd.SetRenderTargets(to.texture, nullptr);
  Copy(device, cmd, from.view, to.texture->format(), CopyKind::kSamePixels, to.texture->width(),
       to.texture->height());
  cmd.Barrier(to.texture, nrhi::ResourceState::kRenderTarget,
              nrhi::ResourceState::kPixelShaderResource);
  cmd.Barrier(from.texture, nrhi::ResourceState::kPixelShaderResource, from_state);
  cmd.FlushBarriers();
}

// Clears the target's surfaces, both the scaled and the fixed-size one: the
// game clears the scene's surfaces before it starts the frame's first
// fixed-size pass, not in the scene's own chunk. The shadow map has just one.
void ScenePass::ClearTarget(nrhi::Cmd& cmd, const SceneTarget& target, const SceneClear& clear,
                            PassSize pass) {
  constexpr uint32_t kClearColor = 0x0F, kClearDepth = 0x10, kClearStencil = 0x20;
  const nrhi::Format format = ColorTargetFormat(target.color_format);
  std::vector<PassSize> sizes{pass};
  if (pass != PassSize::kShadow && scale_ != Scale()) {
    sizes = {PassSize::kGame, PassSize::kScreen};
  }
  for (const PassSize size : sizes) {
    const auto color = color_surfaces_.find(SurfaceKey(target.edram, false, format, size));
    if ((clear.flags & kClearColor) && color != color_surfaces_.end() && color->second.texture) {
      const uint32_t c = clear.color;  // ARGB
      const float rgba[4] = {float((c >> 16) & 0xFF) / 255.0f, float((c >> 8) & 0xFF) / 255.0f,
                             float(c & 0xFF) / 255.0f, float(c >> 24) / 255.0f};
      cmd.ClearRenderTarget(color->second.texture, rgba);
    }
    if (!target.depth_surface) continue;
    const auto depth =
        depth_surfaces_.find(SurfaceKey(target.depth_edram, true, kDepthFormat, size));
    if (depth == depth_surfaces_.end() || !depth->second.texture) continue;
    if (clear.flags & kClearDepth) cmd.ClearDepth(depth->second.texture, clear.depth);
    if (clear.flags & kClearStencil) {
      cmd.ClearStencil(depth->second.texture, uint8_t(clear.stencil));
    }
  }
}

// Native format for a resolve destination. Unsigned normalized formats clamp
// like the game's; the rest keep float range.
static nrhi::Format ResolveFormat(xenos::TextureFormat format) {
  switch (format) {
    case xenos::TextureFormat::k_8_8_8_8:
    case xenos::TextureFormat::k_DXT1:  // the ground, see CopyGround
      return nrhi::Format::kR8G8B8A8_UNORM;
    case xenos::TextureFormat::k_2_10_10_10:
      return nrhi::Format::kR10G10B10A2_UNORM;
    case xenos::TextureFormat::k_8:
      return nrhi::Format::kR8_UNORM;
    case xenos::TextureFormat::k_8_8:
      return nrhi::Format::kR8G8_UNORM;
    case xenos::TextureFormat::k_24_8:
    case xenos::TextureFormat::k_24_8_FLOAT:
    case xenos::TextureFormat::k_32_FLOAT:
      return nrhi::Format::kR32_FLOAT;
    default:
      return nrhi::Format::kR16G16B16A16_FLOAT;
  }
}

// Whether a pass covers the screen, and so renders at the resolution
// multiplier: the frame itself or its half-size copy (particles, depth).
// Smaller ones and other shapes are fixed-size effects.
static bool IsScreenSized(uint32_t width, uint32_t height) {
  return width >= kGameFrameWidth / 2 && width * kGameFrameHeight == height * kGameFrameWidth;
}

ScenePass::PassSize ScenePass::PassSizeOf(uint32_t guest_width, uint32_t guest_height) {
  if (IsScreenSized(guest_width, guest_height)) return PassSize::kScreen;
  if (IsShadowMapSized(guest_width, guest_height)) return PassSize::kShadow;
  return PassSize::kGame;
}

ScenePass::Scale ScenePass::ScaleOf(PassSize pass) const {
  if (pass == PassSize::kScreen) return scale_;
  if (pass == PassSize::kGame) return Scale();
  const float scale = float(shadow_map_size_) / float(kGameShadowMapSize);
  return {scale, scale};
}

bool ScenePass::CreateResolved(nrhi::Device& device, Resolved& entry, uint32_t width,
                               uint32_t height, nrhi::Format format, uint32_t levels) {
  nrhi::TextureDesc desc;
  desc.width = width;
  desc.height = height;
  desc.format = format;
  desc.mip_levels = levels;
  desc.usage = nrhi::kTextureUsageRenderTarget;
  desc.initial_state = nrhi::ResourceState::kPixelShaderResource;
  entry.texture = device.CreateTexture(desc);
  if (!entry.texture) return false;
  entry.plain_view = device.CreateTextureView(entry.texture, nrhi::TextureViewDesc{});
  nrhi::TextureViewDesc swapped;
  swapped.swizzle[0] = nrhi::Swizzle::kZ;
  swapped.swizzle[2] = nrhi::Swizzle::kX;
  entry.swapped_view = device.CreateTextureView(entry.texture, swapped);
  return true;
}

void ScenePass::DestroyResolved(nrhi::Device& device, Resolved& entry) {
  if (entry.reduced) DestroyResolved(device, *entry.reduced);
  for (auto& [swizzle, view] : entry.views) ReleaseLater(view);
  ReleaseLater(entry.plain_view);
  ReleaseLater(entry.swapped_view);
  ReleaseLater(entry.texture);
  entry = Resolved();
}

bool ScenePass::CreateReduced(nrhi::Device& device, Resolved& entry) {
  if (entry.reduced) return true;
  auto reduced = std::make_unique<Resolved>();
  if (!CreateResolved(device, *reduced, entry.guest_width, entry.guest_height,
                      entry.texture->format())) {
    return false;
  }
  entry.reduced = std::move(reduced);
  return true;
}

void ScenePass::Reduce(nrhi::Device& device, nrhi::Cmd& cmd, Resolved& entry) {
  if (entry.reduced_current) return;
  const nrhi::Format format = entry.texture->format();
  nrhi::Texture* target = entry.reduced->texture;
  cmd.Barrier(target, nrhi::ResourceState::kPixelShaderResource,
              nrhi::ResourceState::kRenderTarget);
  cmd.FlushBarriers();
  cmd.SetRenderTargets(target, nullptr);
  const bool depth = format == nrhi::Format::kR32_FLOAT;
  Copy(device, cmd, entry.plain_view, format, depth ? CopyKind::kPickPixels : CopyKind::kResize,
       entry.guest_width, entry.guest_height);
  cmd.Barrier(target, nrhi::ResourceState::kRenderTarget,
              nrhi::ResourceState::kPixelShaderResource);
  cmd.FlushBarriers();
  entry.reduced_current = true;
}

void ScenePass::UpdateScale(nrhi::Device& device) {
  const float multiplier = RenderScale();
  const float output = OutputScale();
  const ScreenFrame frame = CurrentScreenFrame();
  const Scale shape{float(frame.width) / kGameFrameWidth, float(frame.height) / kGameFrameHeight};
  const Scale scale{shape.x * multiplier, shape.y * multiplier};
  output_scale_ = {shape.x * output, shape.y * output};
  // A smaller picture would pick smaller versions of the textures, and what they lack can't
  // be found back.
  constexpr float kBiasSteps = 32.0f;
  texture_bias_ = int32_t(std::lround(std::log2(multiplier / output) * kBiasSteps));
  if (scale == scale_) return;
  shape_ = shape;
  scale_ = scale;
  REXLOG_INFO("Native renderer: 3D resolution {:.2f}x, {} ({}x{})", multiplier, AspectRatioName(),
              ScaledSize(kGameFrameWidth, scale.x), ScaledSize(kGameFrameHeight, scale.y));
  DropFrame();
  DropPassImages(device, PassSize::kGame);
  DropPassImages(device, PassSize::kScreen);
}

void ScenePass::UpdateShadowQuality(nrhi::Device& device) {
  const uint32_t size = ShadowMapSize();
  if (size == shadow_map_size_) return;
  shadow_map_size_ = size;
  REXLOG_INFO("Native renderer: shadow map {0}x{0}", size);
  DropPassImages(device, PassSize::kShadow);
}

void ScenePass::DropPassImages(nrhi::Device& device, PassSize pass) {
  for (auto* surfaces : {&color_surfaces_, &depth_surfaces_}) {
    std::erase_if(*surfaces, [&](const auto& item) {
      const Surface& surface = item.second;
      if (PassSize(item.first >> kPassSizeShift) != pass) return false;
      ReleaseLater(surface.view);
      ReleaseLater(surface.swapped_view);
      ReleaseLater(surface.texture);
      return true;
    });
  }
  // Fixed-size results stay: some carry over between frames (exposure).
  if (pass == PassSize::kGame) return;
  std::erase_if(resolved_, [&](auto& item) {
    Resolved& entry = item.second;
    if (entry.pass != pass) return false;
    std::erase_if(resolved_current_, [&](const auto& current) { return current.second == &entry; });
    if (entry.texture) DestroyResolved(device, entry);
    return true;
  });
}

void ScenePass::Copy(nrhi::Device& device, nrhi::Cmd& cmd, nrhi::TextureView* source,
                     nrhi::Format format, CopyKind kind, uint32_t width, uint32_t height,
                     nrhi::TextureView* ramp) {
  const uint32_t key = uint32_t(format) * uint32_t(CopyKind::kCount) + uint32_t(kind);
  auto it = copy_pipelines_.find(key);
  if (it == copy_pipelines_.end()) {
    nrhi::GraphicsPipelineDesc desc;
    desc.layout = copy_layout_;
    desc.vs = copy_vs_;
    desc.ps = copy_ps_[size_t(kind)];
    desc.rtv_format = format;
    it = copy_pipelines_.emplace(key, device.CreateGraphicsPipeline(desc)).first;
  }
  if (!it->second) return;
  nrhi::Viewport viewport;
  viewport.width = float(width);
  viewport.height = float(height);
  cmd.SetViewport(viewport);
  nrhi::Rect scissor;
  scissor.right = int32_t(width);
  scissor.bottom = int32_t(height);
  cmd.SetScissor(scissor);
  cmd.SetBindingLayout(copy_layout_);
  cmd.SetPipeline(it->second);
  cmd.SetTexturePair(0, source, ramp ? ramp : source);
  cmd.SetPrimitiveTopology(nrhi::PrimitiveTopology::kTriangleList);
  cmd.Draw(3, 0);
}

// Keeps a 256x1 texture of the guest's gamma ramp table, re-uploaded when it
// changes. Returns nullptr while the PWL ramp is active (not handled yet).
nrhi::TextureView* ScenePass::GammaRampFor(const rex::gpu::NativeOutputContext& context) {
  nrhi::Device& device = *context.device;
  nrhi::Cmd& cmd = *context.cmd;
  if (!context.gamma_ramp_table) return nullptr;
  if (context.gamma_ramp_pwl_active) {
    if (!pwl_ramp_warned_) REXLOG_WARN("Native renderer: PWL gamma ramp not applied");
    pwl_ramp_warned_ = true;
    return nullptr;
  }
  constexpr uint32_t kEntries = 256;
  if (!gamma_ramp_) {
    nrhi::TextureDesc desc;
    desc.width = kEntries;
    desc.height = 1;
    desc.format = nrhi::Format::kR10G10B10A2_UNORM;
    desc.initial_state = nrhi::ResourceState::kPixelShaderResource;
    gamma_ramp_ = device.CreateTexture(desc);
    if (!gamma_ramp_) return nullptr;
    gamma_ramp_view_ = device.CreateTextureView(gamma_ramp_, nrhi::TextureViewDesc{});
  }
  // DC_LUT_30_COLOR has blue in the low bits; the texture wants red there.
  std::array<uint32_t, kEntries> packed;
  for (uint32_t i = 0; i < kEntries; ++i) {
    const uint32_t entry = context.gamma_ramp_table[i];
    packed[i] = (entry >> 20 & 0x3FF) | (entry & 0xFFC00) | (entry & 0x3FF) << 20 | 3u << 30;
  }
  if (gamma_ramp_uploaded_ && packed == gamma_ramp_data_) return gamma_ramp_view_;
  nrhi::BufferDesc upload;
  upload.size = sizeof(packed);
  upload.heap = nrhi::HeapKind::kUpload;
  nrhi::Buffer* buffer = device.CreateBuffer(upload);
  void* data = buffer ? device.Map(buffer) : nullptr;
  if (!data) {
    if (buffer) device.DestroyDeferred(buffer);
    return gamma_ramp_uploaded_ ? gamma_ramp_view_ : nullptr;
  }
  std::memcpy(data, packed.data(), sizeof(packed));
  device.Unmap(buffer);
  cmd.Barrier(gamma_ramp_, nrhi::ResourceState::kPixelShaderResource,
              nrhi::ResourceState::kCopyDest);
  cmd.FlushBarriers();
  cmd.CopyBufferToTexture(gamma_ramp_, 0, 0, buffer, 0, sizeof(packed), kEntries, 1, 1);
  cmd.Barrier(gamma_ramp_, nrhi::ResourceState::kCopyDest,
              nrhi::ResourceState::kPixelShaderResource);
  cmd.FlushBarriers();
  device.DestroyDeferred(buffer);
  gamma_ramp_data_ = packed;
  gamma_ramp_uploaded_ = true;
  return gamma_ramp_view_;
}

// Copies the target's color (or depth) into the native texture standing in
// for the destination, from the top-left corner, at the destination's size.
ScenePass::Resolved* ScenePass::ResolvedFor(nrhi::Device& device, const SceneResolve& resolve,
                                            PassSize pass) {
  xenos::TextureFetch f = ToFetch(resolve.fetch);
  xenos::TextureInfo info;
  if (!xenos::TextureInfo::FromFetchConstant(f, &info)) return nullptr;
  const uint32_t width = info.width_minus_1 + 1;
  const uint32_t height = info.height_minus_1 + 1;
  const nrhi::Format format = ResolveFormat(info.format);
  const uint64_t key = uint64_t(resolve.destination) << 32 | (width & 0xFFF) << 20 |
                       (height & 0xFFF) << 8 | uint32_t(pass) << 6 | uint32_t(info.format);
  const Scale scale = ScaleOf(pass);
  const uint32_t native_width = ScaledSize(width, scale.x);
  const uint32_t native_height = ScaledSize(height, scale.y);
  Resolved& entry = resolved_[key];
  entry.guest_width = width;
  entry.guest_height = height;
  entry.pass = pass;
  const uint32_t levels = info.format == xenos::TextureFormat::k_DXT1 ? GroundCopyPass::kLevels : 1;
  if (!entry.texture &&
      !CreateResolved(device, entry, native_width, native_height, format, levels)) {
    return nullptr;
  }
  return &entry;
}

void ScenePass::PlanResolve(nrhi::Device& device, const SceneResolve& resolve, PassSize pass) {
  Resolved* entry = ResolvedFor(device, resolve, pass);
  if (!entry) return;
  resolved_current_[resolve.destination] = entry;
  entry->planned_frame = frame_;
  // The game's last full-size color resolve of a frame is its final image.
  // It's stored in memory order, so a swapped resolve is swapped back here.
  if (!(resolve.flags & kResolveDepth) && entry->guest_width == kGameFrameWidth &&
      entry->guest_height == kGameFrameHeight) {
    building_.image = resolve.swap_red_blue ? entry->swapped_view : entry->plain_view;
    building_.width = entry->texture->width();
    building_.height = entry->texture->height();
  }
}

void ScenePass::Resolve(nrhi::Device& device, nrhi::Cmd& cmd, const Target& source,
                        const SceneResolve& resolve, PassSize pass) {
  const bool depth = (resolve.flags & kResolveDepth) != 0;
  Surface* from = depth ? source.depth : source.color;
  Resolved* result = from ? ResolvedFor(device, resolve, pass) : nullptr;
  if (!result) return;
  Resolved& entry = *result;
  entry.reduced_current = false;

  const nrhi::ResourceState from_state =
      depth ? nrhi::ResourceState::kDepthWrite : nrhi::ResourceState::kRenderTarget;
  cmd.Barrier(from->texture, from_state, nrhi::ResourceState::kPixelShaderResource);
  cmd.Barrier(entry.texture, nrhi::ResourceState::kPixelShaderResource,
              nrhi::ResourceState::kRenderTarget);
  cmd.FlushBarriers();
  cmd.SetRenderTargets(entry.texture, nullptr);
  // Like the GPU, write red and blue exchanged when the resolve asks for it.
  nrhi::TextureView* view = !depth && resolve.swap_red_blue ? from->swapped_view : from->view;
  Copy(device, cmd, view, entry.texture->format(), CopyKind::kSamePixels, entry.texture->width(),
       entry.texture->height());
  cmd.Barrier(from->texture, nrhi::ResourceState::kPixelShaderResource, from_state);
  cmd.Barrier(entry.texture, nrhi::ResourceState::kRenderTarget,
              nrhi::ResourceState::kPixelShaderResource);
  cmd.FlushBarriers();
}

// A native resolve result for a sampled texture, if the frame produced one at
// this address and size; viewed with the fetch constant's swizzle.
ScenePass::Resolved* ScenePass::ResolvedAt(const uint32_t fetch[6]) {
  const xenos::TextureFetch f = ToFetch(fetch);
  xenos::TextureInfo info;
  if (f.dimension != xenos::DataDimension::k2DOrStacked ||
      !xenos::TextureInfo::FromFetchConstant(f, &info)) {
    return nullptr;
  }
  const auto it = resolved_current_.find(info.memory.base_address);
  if (it == resolved_current_.end() || it->second->guest_width != info.width_minus_1 + 1 ||
      it->second->guest_height != info.height_minus_1 + 1) {
    return nullptr;
  }
  return it->second;
}

nrhi::TextureView* ScenePass::NativeResolvedFor(nrhi::Device& device, const uint32_t fetch[6],
                                                PassSize pass,
                                                std::vector<Resolved*>* reduced_inputs) {
  Resolved* found = ResolvedAt(fetch);
  if (!found) return nullptr;
  Resolved& result = *found;
  const xenos::TextureFetch f = ToFetch(fetch);
  // Shadow maps are filtered by the shader at whatever size they have.
  const bool larger = result.texture->width() > result.guest_width ||
                      result.texture->height() > result.guest_height;
  const bool reduce = pass == PassSize::kGame && result.pass == PassSize::kScreen && larger &&
                      CreateReduced(device, result);
  if (reduce) reduced_inputs->push_back(&result);
  Resolved& entry = reduce ? *result.reduced : result;
  const uint32_t swizzle = f.swizzle | uint32_t(f.format) << 12;
  auto view = entry.views.find(swizzle);
  if (view != entry.views.end()) return view->second;
  nrhi::TextureViewDesc desc;
  for (int i = 0; i < 4; ++i) desc.swizzle[i] = NativeSwizzle((f.swizzle >> (i * 3)) & 7, f.format);
  return entry.views.emplace(swizzle, device.CreateTextureView(entry.texture, desc)).first->second;
}

nrhi::TextureView* ScenePass::TextureFor(nrhi::Device& device, nrhi::Cmd& cmd,
                                         const uint32_t fetch[6], PassSize pass,
                                         std::vector<Resolved*>* reduced_inputs, char* source) {
  char unused;
  char& from = source ? *source : unused;
  if (HoldsResolve(uint32_t(ToFetch(fetch).base_address) << 12)) {
    from = 'N';
    if (nrhi::TextureView* view = NativeResolvedFor(device, fetch, pass, reduced_inputs)) {
      ResolvedAt(fetch)->shown_frame = frame_;
      return view;
    }
    // Textures the game rendered in passes that are still emulated come from
    // the emulated GPU's memory (guest RAM holds stale data).
    from = 'E';
    if (nrhi::TextureView* view = resolved_textures_.Get(device, cmd, fetch)) return view;
  }
  from = 'G';
  if (!IsUiTextureSupported(fetch)) return nullptr;
  return textures_.Get(device, cmd, fetch);
}

// A chunk ready to be drawn, any number of times.
struct ScenePass::PreparedChunk {
  struct Draw {
    nrhi::Pipeline* pipeline = nullptr;
    nrhi::Pipeline* find_pipeline = nullptr;     // finds its reflections first, or nullptr
    nrhi::Pipeline* reflect_pipeline = nullptr;  // draws it again with reflections, or nullptr
    bool reflects_at_once = false;               // pipeline has them already
    bool filters_sun_shadow = false;             // the ground, with a shadow filter on
    // Its shaders in containers_, nullptr if they aren't there.
    const ShaderContainer* vertex_shader = nullptr;
    const ShaderContainer* pixel_shader = nullptr;
    bool in_world = false;                       // seen by the camera, not laid over the picture
    nrhi::Buffer* indices = nullptr;             // nullptr: nothing to draw
    uint32_t index_count = 0;
    uint64_t index_offset = 0;  // bytes
    nrhi::TextureView* textures_2d[kTextureSlots2D] = {};
    nrhi::TextureView* textures_cube[kTextureSlots] = {};
    nrhi::TextureView* textures_3d[kTextureSlots] = {};
    SharedConstants shared{};  // without what follows from the other constants
  };

  SceneChunk chunk;
  FrameVector<Draw> draws;  // one per chunk.draws
  PassSize pass = PassSize::kGame;
  Scale scale;
  bool world_pass = false;
  bool reflections = false;
  Reflections reflections_choice = Reflections::kGame;
  bool drops_result = false;  // nothing reads it, or it's there already
  // The draws' constants one frame earlier; empty when they weren't looked for
  // (see draw_match.h).
  std::vector<EarlierConstants> earlier;
  SceneCamera earlier_camera;
  std::vector<uint32_t> moving;  // draws that moved by themselves, in the world pass only
  // Larger resolve results the draws read at guest size (see Reduce).
  std::vector<Resolved*> reduced_inputs;
};

ScenePass::ScenePass() = default;
ScenePass::~ScenePass() = default;

// The game compresses the ground's colors to DXT1 to save memory; this keeps them as they
// are.
bool ScenePass::CopyGround(nrhi::Device& device, nrhi::Cmd& cmd, const PreparedChunk& prepared) {
  const SceneResolve& resolve = prepared.chunk.resolve;
  const uint32_t* picture = prepared.chunk.draws[0].fetch_constants[0];
  std::vector<Resolved*> reduced;  // none: it isn't larger than the game's
  nrhi::TextureView* from = NativeResolvedFor(device, picture, prepared.pass, &reduced);
  Resolved* result = from ? ResolvedFor(device, resolve, prepared.pass) : nullptr;
  if (!result) return false;
  cmd.Barrier(result->texture, nrhi::ResourceState::kPixelShaderResource,
              nrhi::ResourceState::kRenderTarget);
  cmd.FlushBarriers();
  ground_copy_.Copy(cmd, from, result->texture);
  cmd.Barrier(result->texture, nrhi::ResourceState::kRenderTarget,
              nrhi::ResourceState::kPixelShaderResource);
  cmd.FlushBarriers();
  return true;
}

void ScenePass::KeepShownGround(nrhi::Device& device, const PreparedChunk& prepared) {
  const SceneChunk& chunk = prepared.chunk;
  Resolved* entry = ResolvedFor(device, chunk.resolve, prepared.pass);
  if (!entry) return;
  // The colors before they're copied aren't in any picture.
  constexpr uint32_t kColorSize = 512;
  if (chunk.kind == SceneChunk::Kind::kGround && entry->guest_width == kColorSize) return;
  // The frame being made, the one on screen, the one before it, and tiles kept from that.
  constexpr uint64_t kFramesShown = 4;
  const auto shown = [&](const Resolved& ground) {
    return ground.shown_frame && frame_ - ground.shown_frame <= kFramesShown;
  };
  if (!shown(*entry)) return;
  const auto spare = std::ranges::find_if(spare_ground_, [&](const Resolved& ground) {
    return !shown(ground) && ground.guest_width == entry->guest_width;
  });
  if (spare != spare_ground_.end()) {
    std::swap(*spare, *entry);
  } else {
    spare_ground_.push_back(std::exchange(*entry, Resolved()));  // the resolve makes a new one
  }
}

void ScenePass::PlanGround(nrhi::Device& device, const PreparedChunk& prepared) {
  const SceneResolve& resolve = prepared.chunk.resolve;
  PlanResolve(device, resolve, prepared.pass);
  const auto kept = resolved_current_.find(resolve.destination);
  if (kept != resolved_current_.end()) kept->second->ground = true;
}

void ScenePass::ForgetGround(uint32_t address) {
  const auto found = resolved_current_.find(address);
  if (found != resolved_current_.end() && found->second->ground) resolved_current_.erase(found);
}

void ScenePass::Prepare(nrhi::Device& device, nrhi::Cmd& cmd, SceneChunk captured) {
  ++chunk_;
  EnsureFallbacks(device, cmd);
  if (!white_uploaded_) return;
  auto prepared_chunk = std::make_unique<PreparedChunk>();
  PreparedChunk& prepared = *prepared_chunk;
  prepared.chunk = std::move(captured);
  const bool mirror = prepared.chunk.kind == SceneChunk::Kind::kMirror;
  const bool ground = prepared.chunk.kind != SceneChunk::Kind::kPicture && !mirror;
  if (!ground && NeedsMotion()) KeepStreams(prepared.chunk);
  const SceneChunk& chunk = prepared.chunk;

  // The size a chunk ends up copying out is the size its passes render at.
  const xenos::TextureFetch destination = ToFetch(chunk.resolve.fetch);
  const uint32_t guest_width = destination.size_2d.width + 1;
  const uint32_t guest_height = destination.size_2d.height + 1;
  PassSize pass = PassSizeOf(guest_width, guest_height);
  const ShadowFilter shadow_filter = CurrentShadowFilter();
  // With our own shadow filters only grass still reads the blurred shadow map, and the
  // game's size is enough for that.
  if (shadow_filter != ShadowFilter::kGame && chunk.draws.size() == 1 &&
      (chunk.draws[0].pixel_shader == kShadowBlurPixelShader ||
       chunk.draws[0].pixel_shader == kShadowBlurPixelShader2)) {
    pass = PassSize::kGame;
  }
  Scale scale = ScaleOf(pass);
  if (pass == PassSize::kScreen) {
    // Not quite scale_ where that gives a fraction of a pixel.
    scale.x = float(ScaledSize(guest_width, scale_.x)) / float(guest_width);
    scale.y = float(ScaledSize(guest_height, scale_.y)) / float(guest_height);
  }

  prepared.pass = pass;
  prepared.scale = scale;
  // The depth changes less from one of our smaller pixels to the next.
  for (SceneDraw& draw : prepared.chunk.draws) {
    draw.depth_bias_slope_scaled *= std::max(scale.x, scale.y);
  }

  if (chunk.kind == SceneChunk::Kind::kGroundCompress) {  // none of its draws are needed
    KeepShownGround(device, prepared);
    if (CopyGround(device, cmd, prepared)) PlanGround(device, prepared);
    return;
  }

  // Size the generated index buffers for the whole chunk first. Growing one
  // replaces it, and DestroyDeferred frees the old buffer object at once
  // (only the GPU memory waits), so a draw prepared before the growth would
  // bind a dangling buffer: boost particles grew them mid-chunk and hung
  // the GPU on a garbage index buffer address.
  for (const SceneDraw& draw : chunk.draws) {
    uint32_t unused;
    if (draw.generated_primitive) {
      GeneratedIndicesFor(device, draw.generated_primitive, draw.index_count, unused);
    }
  }
  // With room for the draws that StartFrame may add.
  prepared.draws.reserve(chunk.draws.size() + chunk.draws.size() / 8);
  prepared.draws.resize(chunk.draws.size());

  // Each draw's bound depth surface (or none) and color format: pipelines
  // differ by both.
  std::vector<bool> depth_target(chunk.draws.size(), false);
  std::vector<nrhi::Format> color_format(chunk.draws.size(), nrhi::Format::kR8G8B8A8_UNORM);
  bool depth_bound = false;
  nrhi::Format bound_format = nrhi::Format::kR8G8B8A8_UNORM;
  for (const SceneStep& step : chunk.steps) {
    if (step.kind == SceneStep::Kind::kTarget) {
      depth_bound = chunk.targets[step.index].depth_surface != 0;
      bound_format = ColorTargetFormat(chunk.targets[step.index].color_format);
    } else if (step.kind == SceneStep::Kind::kDraw) {
      depth_target[step.index] = depth_bound;
      color_format[step.index] = bound_format;
    }
  }

  const bool smaa = CurrentAntiAliasing() == AntiAliasing::kGame && !UsesTemporalUpscaling();
  // Without SMAA its last pass would only copy the picture. That is still in the render
  // target, so its result is taken from there; the smoke is already where it belongs.
  if (!smaa && chunk.draws.size() == 1 && IsSmaaPixelShader(chunk.draws[0].pixel_shader)) {
    prepared.drops_result =
        chunk.draws[0].pixel_shader != kSmaaBlendPixelShader ||
        ResolvedAt(chunk.draws[0].fetch_constants[0]) == ResolvedFor(device, chunk.resolve, pass);
  }
  // The frame's first full-size pass draws the whole world, riders last. Water,
  // glass, dust and other effects come in later passes.
  const bool full_size = guest_width == kGameFrameWidth && guest_height == kGameFrameHeight;
  const bool world_pass = full_size && !world_drawn_ && !chunk.draws.empty();
  const Reflections reflections_choice = ScreenReflections();
  const bool reflections = reflections_choice != Reflections::kGame &&
                           chunk.camera.projection[0] != 0.0f &&
                           (world_pass || (full_size && world_copied_)) &&
                           world_color_.Resize(device, ScaledSize(guest_width, scale_.x),
                                               ScaledSize(guest_height, scale_.y),
                                               nrhi::Format::kR16G16B16A16_FLOAT) &&
                           world_depth_.Resize(device, ScaledSize(guest_width, scale_.x),
                                               ScaledSize(guest_height, scale_.y),
                                               nrhi::Format::kR32_FLOAT);
  constexpr nrhi::Format kFoundReflections = nrhi::Format::kR16G16B16A16_FLOAT;
  const bool finds_reflections =
      reflections && reflections_choice != Reflections::kFull &&
      found_reflections_.Resize(device, ScaledSize(guest_width, scale_.x),
                                ScaledSize(guest_height, scale_.y), kFoundReflections);
  prepared.world_pass = world_pass;
  prepared.reflections = reflections;
  prepared.reflections_choice = reflections_choice;
  // Most draws use the textures of others before them. By their fetch constant.
  struct FoundTexture {
    nrhi::TextureView* view;
  };
  std::unordered_map<uint64_t, FoundTexture> found_textures;
  if (world_pass) textures_.CheckAhead();
  for (size_t i = 0; i < chunk.draws.size(); ++i) {
    const SceneDraw& draw = chunk.draws[i];
    const VertexLayout& layout = chunk.layouts[draw.layout];
    PreparedChunk::Draw& p = prepared.draws[i];
    // Culling both faces draws no triangles (D3D12 can't express it).
    // So does an alpha test that never passes.
    const bool culled =
        (draw.generated_primitive != kPrimitiveRectangleList &&
         (draw.mode_control & (kCullFront | kCullBack)) == (kCullFront | kCullBack)) ||
        ((draw.color_control & kAlphaTestEnable) && (draw.color_control & 7) == kAlphaFuncNever) ||
        (!smaa && IsSmaaPixelShader(draw.pixel_shader));
    const ReflectionKind reflection =
        reflections && !culled && depth_target[i]
            ? ReflectionKindOf(draw.pixel_shader,
                               &chunk.pixel_constants[size_t(draw.first_constant) *
                                                      kPixelConstantCount])
            : ReflectionKind::kNone;
    const uint32_t pixel_spec = PixelSpecFor(draw);
    const bool reflects_at_once = reflection == ReflectionKind::kWater && !world_pass;
    const bool reflects_again =
        reflection == ReflectionKind::kSolid && world_pass && (draw.depth_control & kDepthWrite);
    const bool finds_first = finds_reflections && (reflects_at_once || reflects_again);
    const uint32_t reflect_spec =
        pixel_spec | (finds_first ? kSpecFoundReflections : kSpecReflections);
    p.pipeline = culled ? nullptr
                        : PipelineFor(device, draw, depth_target[i], color_format[i],
                                      reflects_at_once ? reflect_spec : pixel_spec,
                                      draw.depth_control);
    p.reflects_at_once = reflects_at_once;
    p.reflect_pipeline =
        reflects_again ? PipelineFor(device, draw, true, color_format[i],
                                     reflect_spec, kDepthOnlySameSurface)
                       : nullptr;
    p.find_pipeline =
        finds_first ? PipelineFor(device, draw, true, kFoundReflections,
                                  pixel_spec | kSpecFindReflections,
                                  reflects_again ? kDepthOnlySameSurface
                                                 : draw.depth_control & ~kDepthWrite)
                    : nullptr;
    if (!p.pipeline) {
      p.indices = nullptr;
    } else if (draw.generated_primitive) {
      p.indices = GeneratedIndicesFor(device, draw.generated_primitive, draw.index_count,
                                      p.index_count);
    } else {
      const xenos::Endian index_endian =
          draw.index_32bit ? xenos::Endian::k8in32 : xenos::Endian::k8in16;
      const IndexMemory::Piece piece = GuestIndicesFor(
          device, draw.index_address, draw.index_buffer_size, uint32_t(index_endian));
      p.indices = piece.buffer;
      p.index_offset = piece.offset;
      p.index_count = draw.index_count;
    }

    p.in_world = pass == PassSize::kScreen && HasPerspective(chunk, draw);
    const auto container_of = [&](uint64_t shader) {
      const auto found = containers_.find(shader);
      return found == containers_.end() ? nullptr : &found->second;
    };
    p.vertex_shader = container_of(draw.vertex_shader);
    p.pixel_shader = container_of(draw.pixel_shader);
    SharedConstants& shared = p.shared;
    for (uint32_t slot = 0; slot < kTextureSlots; ++slot) {
      p.textures_3d[slot] = white_views_[1];
      p.textures_cube[slot] = white_views_[2];
    }
    for (uint32_t slot = 0; slot < kTextureSlots2D; ++slot) {
      p.textures_2d[slot] = white_views_[0];
      if (!p.indices) continue;
      const uint32_t* fetch = draw.fetch_constants[slot];
      if (slot < kTextureSlots) {
        shared.texture_2d[slot] = shared.texture_3d[slot] = shared.texture_cube[slot] = slot;
        shared.sampler[slot] = SamplerIndex(fetch, texture_bias_);
      }
      // Each dimension has its own table (the shader picks by fetch type).
      const uint64_t key = rex::HashXXH3(
          std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(fetch), 6 * sizeof(*fetch)));
      const auto [found, added] = found_textures.try_emplace(key);
      if (added) {
        found->second.view = TextureFor(device, cmd, fetch, pass, &prepared.reduced_inputs);
      }
      nrhi::TextureView* view = found->second.view;
      if (view) {
        if (IsCubeTexture(fetch)) {
          if (slot < kTextureSlots) p.textures_cube[slot] = view;
        } else if (IsVolumeTexture(fetch)) {
          if (slot < kTextureSlots) p.textures_3d[slot] = view;
        } else {
          p.textures_2d[slot] = view;
        }
      }
    }
    for (uint32_t v = 0; v < 4; ++v) {
      const uint32_t slot = kTextureSlots + v;
      shared.vertex_fetch[v][0] = slot;
      shared.vertex_fetch[v][3] = SamplerIndex(draw.fetch_constants[slot], 0);
    }
    std::memcpy(shared.fetch_constants, draw.fetch_constants, sizeof(shared.fetch_constants));
    for (uint32_t s = 0; s < kStreamCount; ++s) shared.stream_strides[s] = draw.stream_strides[s] / 4;
    shared.base_vertex = draw.base_vertex;
    shared.booleans = draw.booleans;
    shared.alpha_threshold = draw.alpha_ref;
    shared.alpha_to_mask = draw.color_control >> 24;
    // Direct3D 9 pixel centers sit on whole coordinates, D3D12's half a pixel
    // further: shift geometry half a pixel right and down, as the emulator
    // does (oPos.xy = oPos.xy * g_PositionScale + g_HalfPixelOffset * oPos.w).
    // Half a scaled pixel: the post passes sample at position / size, so each
    // pixel then reads its own texel at any scale, as at 1x.
    constexpr uint32_t kPixelCenterHalf = 1;  // PA_SU_VTX_CNTL.pix_center
    if (!(draw.vertex_control & kPixelCenterHalf) && draw.viewport[2] > 0 &&
        draw.viewport[3] > 0) {
      shared.half_pixel_offset[0] = 1.0f / (draw.viewport[2] * scale.x);
      shared.half_pixel_offset[1] = -1.0f / (draw.viewport[3] * scale.y);
    }
    shared.pixel_scale[0] = 1.0f / scale.x;
    shared.pixel_scale[1] = 1.0f / scale.y;
    shared.shadow_filter = uint32_t(shadow_filter);
    if (draw.pixel_shader == kShadowBlurPixelShader) {
      std::memcpy(sun_shadow_fetch_, draw.fetch_constants[0], sizeof(sun_shadow_fetch_));
    } else if (draw.pixel_shader == kGroundPixelShader && shadow_filter != ShadowFilter::kGame) {
      nrhi::TextureView* map =
          sun_shadow_fetch_[1]
              ? TextureFor(device, cmd, sun_shadow_fetch_, pass, &prepared.reduced_inputs)
              : nullptr;
      if (map) {
        p.textures_2d[kGroundShadowMapSlot] = map;
        p.filters_sun_shadow = true;
      } else {
        shared.shadow_filter = uint32_t(ShadowFilter::kGame);
      }
    }
    shared.position_scale[0] = shared.position_scale[1] = 1.0f;
    if (draw.positions_in_pixels && draw.viewport[2] > 0 && draw.viewport[3] > 0) {
      // Pixels to clip space, undoing the viewport the draw is replayed with.
      shared.position_scale[0] = 2.0f / draw.viewport[2];
      shared.position_scale[1] = -2.0f / draw.viewport[3];
      shared.half_pixel_offset[0] -= 1.0f + 2.0f * draw.viewport[0] / draw.viewport[2];
      shared.half_pixel_offset[1] += 1.0f + 2.0f * draw.viewport[1] / draw.viewport[3];
      if (pass == PassSize::kScreen) {
        // The movie player: a centered 16:9 picture on screens of other shapes.
        shared.position_scale[0] /= shape_.x;
        shared.position_scale[1] /= shape_.y;
        shared.half_pixel_offset[0] /= shape_.x;
        shared.half_pixel_offset[1] /= shape_.y;
      }
    }
  }
  textures_.FinishUploads();

  // What later chunks need to know about this one.
  if (world_pass) {
    world_drawn_ = true;
    world_copied_ = reflections;
  }
  if (ground) {
    // Drawn at once, and once: it isn't part of a picture.
    KeepShownGround(device, prepared);
    DrawChunk(device, cmd, prepared);
    PlanGround(device, prepared);
    return;
  }
  PlanResolve(device, chunk.resolve, pass);
  building_.chunks.push_back(std::move(prepared_chunk));
}

// Where the kept streams are in the buffer of UploadConstants.
uint64_t StreamsOffset(const SceneChunk& chunk) {
  return std::max<uint64_t>(1, chunk.draws.size()) * kDrawConstantBytes;
}

// Of the vertices kept, after the bones there.
uint32_t VerticesOffset(const SceneChunk& chunk) {
  return uint32_t(chunk.bones.size() * sizeof(float));
}

// For motion vectors there follow the bones of the picture before, from the start
// of the kept streams, and one block of vertex constants per moving draw, from the
// start of the buffer.
uint32_t EarlierBonesOffset(const SceneChunk& chunk) {
  constexpr size_t kPastLastValue = 16;  // room to read four values at the last one
  return uint32_t((VerticesOffset(chunk) + chunk.vertices.size() + kPastLastValue + 15) & ~15);
}
uint64_t EarlierConstantsOffset(const SceneChunk& chunk) {
  const uint64_t end = StreamsOffset(chunk) + EarlierBonesOffset(chunk) + VerticesOffset(chunk);
  return (end + nrhi::kBufferOffsetAlignment - 1) & ~uint64_t(nrhi::kBufferOffsetAlignment - 1);
}

// How many floats of a draw's constants the shader reads, of the most there are.
uint32_t ConstantsReadBy(const ShaderContainer* shader, uint32_t most) {
  return shader ? std::min(shader->constant_registers * 4, most) : most;
}

nrhi::Buffer* ScenePass::UploadConstants(nrhi::Device& device, const PreparedChunk& prepared,
                                         bool with_motion) {
  const SceneChunk& chunk = prepared.chunk;
  // The kept streams follow the draws' constants: bones, then vertices.
  const uint64_t streams_offset = StreamsOffset(chunk);
  const uint32_t vertices_offset = VerticesOffset(chunk);
  const uint64_t size =
      with_motion ? EarlierConstantsOffset(chunk) + prepared.moving.size() * kVertexConstantBytes
                  : streams_offset + EarlierBonesOffset(chunk);
  const auto [constants, mapped] = uploads_.Take(device, size);
  if (!constants) return nullptr;
  const SceneCamera& camera = chunk.camera;
  if (!chunk.vertices.empty()) {
    std::memcpy(mapped + streams_offset + vertices_offset, chunk.vertices.data(),
                chunk.vertices.size());
  }
  // First what several draws can share.
  std::set<uint32_t> bones_done;  // draws of one rider share them
  for (size_t i = 0; i < chunk.draws.size(); ++i) {
    const SceneDraw& draw = chunk.draws[i];
    if (!prepared.draws[i].indices) continue;
    if (!draw.bone_floats || !bones_done.insert(draw.first_bone).second) continue;
    std::memcpy(reinterpret_cast<float*>(mapped + streams_offset) + draw.first_bone,
                &chunk.bones[draw.first_bone], draw.bone_floats * sizeof(float));
  }
  const auto upload_draw = [&](size_t i) {
    // Put together here first, as the upload buffer is slow to read.
    alignas(16) float vertex_out[kVertexConstantCount];
    alignas(16) float pixel_out[kPixelConstantCount];
    constexpr uint32_t kSunShadowFloats = 16;  // copied from the start, see below
    const SceneDraw& draw = chunk.draws[i];
    const PreparedChunk::Draw& p = prepared.draws[i];
    if (!p.indices) return;
    uint8_t* out = mapped + i * kDrawConstantBytes;
    const float* vertex = &chunk.vertex_constants[size_t(draw.first_constant) * kVertexConstantCount];
    const float* pixel = &chunk.pixel_constants[size_t(draw.first_constant) * kPixelConstantCount];
    const uint32_t vertex_count =
        std::max(ConstantsReadBy(p.vertex_shader, kVertexConstantCount), kSunShadowFloats);
    const uint32_t pixel_count = ConstantsReadBy(p.pixel_shader, kPixelConstantCount);
    std::memcpy(vertex_out, vertex, vertex_count * sizeof(float));
    std::memcpy(pixel_out, pixel, pixel_count * sizeof(float));
    SharedConstants shared = p.shared;
    if (p.in_world) {
      // Pixels to clip space, where the picture is 2 wide and 2 high.
      shared.half_pixel_offset[0] += shift_.x * 2.0f / (kGameFrameWidth * prepared.scale.x);
      shared.half_pixel_offset[1] -= shift_.y * 2.0f / (kGameFrameHeight * prepared.scale.y);
    }
    shared.shadow_filter |= shadow_noise_ << kShadowNoiseShift;
    shared.earlier_streams = EarlierBonesOffset(chunk);
    constexpr uint32_t kKeptStream = 1;  // the fetch constant's type, see shader_common.h
    if (draw.bone_floats) {
      const uint32_t offset = draw.first_bone * uint32_t(sizeof(float));
      uint32_t* fetch = &shared.fetch_constants[0][0] + SceneDraw::VertexFetchIndex(kBoneStream);
      fetch[0] = offset | kKeptStream;
      fetch[1] = 0;  // in the PC's byte order
    }
    if (draw.vertex_bytes) {
      uint32_t* fetch = &shared.fetch_constants[0][0] + SceneDraw::VertexFetchIndex(0);
      fetch[0] = (vertices_offset + draw.first_vertex_byte) | kKeptStream;
    }
    if (p.filters_sun_shadow) {
      static_assert(sizeof(shared.sun_shadow_matrix) == kSunShadowFloats * sizeof(float));
      std::memcpy(shared.sun_shadow_matrix, vertex_out, sizeof(shared.sun_shadow_matrix));
    }
    if (p.reflects_at_once || p.reflect_pipeline) {
      SetReflectionConstants(shared, camera, *world_color_.texture,
                             float(ReflectionSteps(prepared.reflections_choice)),
                             p.reflects_at_once);
    }
    AdaptConstants(p.vertex_shader, vertex_out, prepared.scale);
    AdaptConstants(p.pixel_shader, pixel_out, prepared.scale);
    std::memcpy(out, vertex_out, vertex_count * sizeof(float));
    std::memcpy(out + kVertexConstantBytes, pixel_out, pixel_count * sizeof(float));
    std::memcpy(out + kVertexConstantBytes + kPixelConstantBytes, &shared, sizeof(shared));
  };
  constexpr size_t kDrawsAtOnce = 64;
  ParallelFor(chunk.draws.size(), kDrawsAtOnce, [&](size_t first, size_t last) {
    for (size_t i = first; i < last; ++i) upload_draw(i);
  });
  if (!with_motion) return constants;

  // The moving draws once more, as the frame before had them.
  uint8_t* earlier_constants = mapped + EarlierConstantsOffset(chunk);
  uint8_t* earlier_bones = mapped + streams_offset + EarlierBonesOffset(chunk);
  bones_done.clear();
  alignas(16) float vertex_out[kVertexConstantCount];
  for (const uint32_t i : prepared.moving) {
    const SceneDraw& draw = chunk.draws[i];
    const EarlierConstants& earlier = prepared.earlier[i];
    const ShaderContainer* shader = prepared.draws[i].vertex_shader;
    const uint32_t count = ConstantsReadBy(shader, kVertexConstantCount);
    BlendVertexConstants(earlier,
                         &chunk.vertex_constants[size_t(draw.first_constant) * kVertexConstantCount],
                         0.0f, vertex_out, count);
    AdaptConstants(shader, vertex_out, prepared.scale);
    std::memcpy(earlier_constants, vertex_out, count * sizeof(float));
    earlier_constants += kVertexConstantBytes;
    if (draw.bone_floats && bones_done.insert(draw.first_bone).second) {
      const float* bones = &chunk.bones[draw.first_bone];
      std::memcpy(earlier_bones + draw.first_bone * sizeof(float),
                  earlier.bones ? earlier.bones : bones, draw.bone_floats * sizeof(float));
    }
  }
  return constants;
}

namespace {

WorldDepth WorldDepthFor(const SceneCamera& camera, float min_depth, float max_depth) {
  WorldDepth result;
  result.min = min_depth;
  result.max = max_depth;
  // z / w = slope - offset / meters: 0 at the near plane and 1 at the far one.
  const float slope = std::abs(camera.projection[10]);
  const float offset = std::abs(camera.projection[14]);
  if (slope > 0.0f && offset > 0.0f) {
    result.near_plane = offset / slope;
    if (slope > 1.0f) result.far_plane = offset / (slope - 1.0f);
  }
  if (camera.projection[5] != 0.0f) {
    result.vertical_view = 2.0f * std::atan(1.0f / std::abs(camera.projection[5]));
  }
  return result;
}

}  // namespace

bool ScenePass::DrawCameraMotion(nrhi::Device& device, nrhi::Cmd& cmd,
                                 const PreparedChunk& prepared, nrhi::TextureView* depth) {
  // The matrix that the world is drawn with. Taken from a draw instead of the
  // camera, as it's the draws' matrices that are matched.
  const SceneChunk& chunk = prepared.chunk;
  const int camera_draw = FindCameraDraw(chunk, containers_);
  if (camera_draw < 0) return false;
  const SceneDraw& draw = chunk.draws[camera_draw];
  const size_t first = size_t(containers_.at(draw.vertex_shader).screen_matrix) * 4;
  const float* latest =
      &chunk.vertex_constants[size_t(draw.first_constant) * kVertexConstantCount + first];
  float before[16], now[16];
  std::copy_n(latest, 16, before);
  std::copy_n(latest, 16, now);
  if (matched_ && prepared.earlier[camera_draw].vertex) {
    const float* earlier = prepared.earlier[camera_draw].vertex + first;
    std::copy_n(earlier, 16, before);
  }
  depth_range_ = WorldDepthFor(chunk.camera, draw.viewport[4], draw.viewport[5]);
  return motion_.DrawCamera(device, cmd, depth, ScaledSize(kGameFrameWidth, scale_.x),
                            ScaledSize(kGameFrameHeight, scale_.y), before, now,
                            draw.viewport[4], draw.viewport[5]);
}

bool ScenePass::HasPerspective(const SceneChunk& chunk, const SceneDraw& draw) const {
  const auto shader = containers_.find(draw.vertex_shader);
  if (shader == containers_.end() || shader->second.projection < 0) return false;
  const float* matrix = &chunk.vertex_constants[size_t(draw.first_constant) * kVertexConstantCount +
                                                size_t(shader->second.projection) * 4];
  // The last row makes w, by which the place on the screen is divided.
  return matrix[12] != 0.0f || matrix[13] != 0.0f || matrix[14] != 0.0f;
}

nrhi::Pipeline* ScenePass::MotionPipelineFor(nrhi::Device& device, const SceneDraw& draw) {
  const uint32_t cull = draw.mode_control & kCullBits;
  const uint64_t key = draw.vertex_shader ^ (uint64_t(cull) << 56);
  const auto [it, added] = motion_pipelines_.try_emplace(key, nullptr);
  if (!added) return it->second;
  nrhi::GraphicsPipelineDesc desc;
  desc.layout = layout_;
  desc.vs = ShaderFor(device, draw.vertex_shader, kSpecEarlierPlace);
  desc.ps = moving_ps_;
  desc.cull = CullModeFor(cull);
  desc.front_counter_clockwise = (cull & kFrontClockwise) == 0;
  desc.rtv_format = MotionPass::kFormat;
  if (!desc.vs || !desc.ps) return nullptr;
  const WorkTimer timer(Work::kPipelines);
  return it->second = device.CreateGraphicsPipeline(desc);
}

void ScenePass::StartFrame() {
  previous_ = std::move(current_);
  current_ = std::move(building_);
  building_ = {};
  world_drawn_ = false;
  world_copied_ = false;
  matched_ = false;
  // After a frame that was never shown, the last picture's places don't fit.
  if (!shown_) ForgetPictures();
  shown_ = false;
  if (!NeedsMotion() || !current_.image || previous_.chunks.empty()) {
    ForgetPictures();
    return;
  }
  const SceneCamera& camera_before = previous_.chunks.back()->chunk.camera;
  const SceneCamera& camera_now = current_.chunks.back()->chunk.camera;
  if (!SameShot(camera_before, camera_now)) {
    ForgetPictures();
    return;
  }
  std::vector<const SceneChunk*> before, now;
  std::vector<const std::vector<EarlierConstants>*> before_earlier;
  for (const auto& prepared : previous_.chunks) {
    before.push_back(&prepared->chunk);
    before_earlier.push_back(&prepared->earlier);
  }
  for (const auto& prepared : current_.chunks) now.push_back(&prepared->chunk);
  std::vector<Motion> motions;
  std::vector<std::vector<EarlierConstants>> earlier =
      MatchDraws(before, before_earlier, now, containers_, motions);
  for (size_t i = 0; i < current_.chunks.size(); ++i) {
    PreparedChunk& prepared = *current_.chunks[i];
    prepared.earlier = std::move(earlier[i]);
    prepared.earlier_camera = camera_before;
    if (!prepared.world_pass) continue;
    for (size_t d = 0; d < prepared.earlier.size(); ++d) {
      const SceneDraw& draw = prepared.chunk.draws[d];
      if (prepared.earlier[d].moves && prepared.draws[d].indices &&
          !draw.generated_primitive && (draw.depth_control & kDepthWrite)) {
        prepared.moving.push_back(uint32_t(d));
      }
    }
  }
  matched_ = true;
}

void ScenePass::DrawChunk(nrhi::Device& device, nrhi::Cmd& cmd, const PreparedChunk& prepared) {
  const SceneChunk& chunk = prepared.chunk;
  const PassSize pass = prepared.pass;
  const Scale scale = prepared.scale;
  const bool with_motion = prepared.world_pass && NeedsMotion();
  const bool effects = std::any_of(prepared.draws.begin(), prepared.draws.end(),
                                   [](const PreparedChunk::Draw& draw) { return draw.in_world; });
  cmd.ProfileRegion(chunk.kind == SceneChunk::Kind::kMirror ? "sea reflection"
                    : chunk.kind != SceneChunk::Kind::kPicture ? "ground textures"
                    : prepared.world_pass       ? "world"
                    : pass == PassSize::kShadow ? "shadow map"
                    : pass != PassSize::kScreen ? "small passes"
                    : effects && (chunk.resolve.fetch[2] & 0x1FFF) + 1 < kGameFrameWidth
                        ? "smoke and dust"
                    : effects ? "water, glass, effects"
                                                : "picture passes");
  nrhi::Buffer* constants = UploadConstants(device, prepared, with_motion);
  if (!constants) return;
  // Everything that records copies comes before the render target pass.
  for (const SceneTarget& target : chunk.targets) TargetFor(device, target, pass);
  for (Resolved* input : prepared.reduced_inputs) Reduce(device, cmd, *input);

  cmd.PrepareGuestGpuMemoryRead();
  cmd.FlushBarriers();

  // Replay the steps in order.
  Target target;
  const SceneTarget* guest_target = nullptr;
  nrhi::Viewport viewport;
  const auto bind_images = [&](nrhi::Texture* color, nrhi::Texture* depth) {
    cmd.SetRenderTargets(color, depth);
    nrhi::Rect scissor;
    scissor.right = int32_t(color->width());
    scissor.bottom = int32_t(color->height());
    cmd.SetScissor(scissor);
    viewport = nrhi::Viewport();
    viewport.width = float(color->width());
    viewport.height = float(color->height());
    cmd.SetViewport(viewport);
    cmd.SetBindingLayout(layout_);
    cmd.SetSamplerTable(kParamSamplers, samplers_);
    cmd.SetPrimitiveTopology(nrhi::PrimitiveTopology::kTriangleList);
    cmd.SetBufferSrv(kParamGuestMemory, device.GuestGpuMemory(), 0);
    if (chunk.bones.empty() && chunk.vertices.empty()) {
      cmd.SetBufferSrv(kParamKeptStreams, device.GuestGpuMemory(), 0);  // not read
    } else {
      cmd.SetBufferSrv(kParamKeptStreams, constants, StreamsOffset(chunk));
    }
  };
  const auto bind_target = [&] {
    bind_images(target.color->texture, target.depth ? target.depth->texture : nullptr);
  };
  // motion_depth: the scene's depth, for a pipeline of MotionPipelineFor.
  const auto replay_draw = [&](size_t i, nrhi::Pipeline* pipeline,
                               nrhi::TextureView* motion_depth = nullptr) {
    const SceneDraw& draw = chunk.draws[i];
    const PreparedChunk::Draw& p = prepared.draws[i];
    nrhi::Viewport draw_viewport;
    draw_viewport.x = draw.viewport[0] * scale.x;
    draw_viewport.y = draw.viewport[1] * scale.y;
    draw_viewport.width = draw.viewport[2] > 0.0f ? draw.viewport[2] * scale.x
                                                  : float(target.color->texture->width());
    draw_viewport.height = draw.viewport[3] > 0.0f ? draw.viewport[3] * scale.y
                                                   : float(target.color->texture->height());
    draw_viewport.min_depth = draw.viewport[4];
    draw_viewport.max_depth = draw.viewport[5];
    if (std::memcmp(&draw_viewport, &viewport, sizeof(viewport)) != 0) {
      viewport = draw_viewport;
      cmd.SetViewport(viewport);
    }
    const uint64_t offset = i * kDrawConstantBytes;
    cmd.SetPipeline(pipeline);
    if (draw.depth_control & kStencilEnable) cmd.SetStencilRef(uint8_t(draw.stencil_ref_mask));
    cmd.SetConstantBuffer(kParamVertexConstants, constants, offset);
    cmd.SetConstantBuffer(kParamPixelConstants, constants, offset + kVertexConstantBytes);
    cmd.SetConstantBuffer(kParamSharedConstants, constants,
                          offset + kVertexConstantBytes + kPixelConstantBytes);
    if (motion_depth) {
      nrhi::TextureView* textures[kTextureSlots2D];
      std::copy(std::begin(p.textures_2d), std::end(p.textures_2d), textures);
      textures[kMotionDepthSlot] = motion_depth;
      cmd.SetTextures(kParamTextures2D, textures, kTextureSlots2D);
    } else if (p.reflects_at_once || p.reflect_pipeline) {
      nrhi::TextureView* textures[kTextureSlots2D];
      std::copy(std::begin(p.textures_2d), std::end(p.textures_2d), textures);
      const bool shows_found = p.find_pipeline && pipeline != p.find_pipeline;
      textures[kReflectionColorSlot] = shows_found ? found_reflections_.view : world_color_.view;
      textures[kReflectionDepthSlot] = world_depth_.view;
      cmd.SetTextures(kParamTextures2D, textures, kTextureSlots2D);
    } else {
      cmd.SetTextures(kParamTextures2D, p.textures_2d, kTextureSlots2D);
    }
    cmd.SetTextures(kParamTexturesCube, p.textures_cube, kTextureSlots);
    cmd.SetTextures(kParamTextures3D, p.textures_3d, kTextureSlots);
    if (draw.generated_primitive) {
      cmd.SetIndexBuffer32(p.indices, 0, p.index_count * 4);
    } else if (draw.index_32bit) {
      cmd.SetIndexBuffer32(p.indices, p.index_offset, draw.index_buffer_size);
    } else {
      cmd.SetIndexBuffer(p.indices, p.index_offset, draw.index_buffer_size);
    }
    // The base vertex reaches the shader as a constant (see SharedConstants).
    cmd.DrawIndexed(p.index_count, draw.start_index, 0);
  };
  // Finds the reflections of these draws below full resolution. Unbinds the target.
  const auto find_reflections = [&](const std::vector<size_t>& draws) {
    nrhi::Texture* found = found_reflections_.texture;
    cmd.Barrier(found, nrhi::ResourceState::kPixelShaderResource,
                nrhi::ResourceState::kRenderTarget);
    cmd.FlushBarriers();
    constexpr float kNotSearched[4] = {0.0f, 0.0f, 0.0f, -1.0f};
    cmd.ClearRenderTarget(found, kNotSearched);
    bind_images(found, target.depth->texture);
    // The pixels across that share one reflection.
    cmd.SetShadingSize(uint32_t(prepared.reflections_choice));
    for (const size_t i : draws) replay_draw(i, prepared.draws[i].find_pipeline);
    cmd.SetShadingSize(1);
    cmd.Barrier(found, nrhi::ResourceState::kRenderTarget,
                nrhi::ResourceState::kPixelShaderResource);
    cmd.FlushBarriers();
  };
  bool sky_copied = false;
  std::vector<size_t> reflecting;  // draws of the current target to draw again
  for (const SceneStep& step : chunk.steps) {
    if (step.kind == SceneStep::Kind::kTarget) {
      guest_target = &chunk.targets[step.index];
      const Target previous = target;
      target = TargetFor(device, *guest_target, pass);
      if (target.color != previous.color || target.depth != previous.depth) reflecting.clear();
      if (target.color) bind_target();
      continue;
    }
    if (!target.color) continue;
    if (step.kind == SceneStep::Kind::kClear) {
      ClearTarget(cmd, *guest_target, chunk.clears[step.index], pass);
      continue;
    }
    if (prepared.drops_result) continue;
    const PreparedChunk::Draw& p = prepared.draws[step.index];
    if (!p.indices) continue;
    if (p.reflects_at_once && !sky_copied) {
      CopyWorldColor(device, cmd, target);
      std::vector<size_t> see_through;  // glass and water from here on
      for (size_t i = step.index; i < prepared.draws.size(); ++i) {
        if (prepared.draws[i].find_pipeline && prepared.draws[i].indices) see_through.push_back(i);
      }
      if (!see_through.empty()) find_reflections(see_through);
      bind_target();
      sky_copied = true;
    }
    const bool sea_test = chunk.draws[step.index].pixel_shader == kSeaTestPixelShader;
    if (sea_test) cmd.StartPixelCount();
    replay_draw(step.index, p.pipeline);
    if (sea_test) cmd.EndPixelCount();
    if (p.reflect_pipeline) reflecting.push_back(step.index);
  }
  if (prepared.world_pass && target.color && target.depth) {
    if (prepared.reflections) {
      cmd.ProfileRegion("reflections");
      CopyWorldColor(device, cmd, target);
      CopyWorldDepth(device, cmd, target);
      if (!reflecting.empty()) {
        if (prepared.draws[reflecting[0]].find_pipeline) find_reflections(reflecting);
        bind_target();
        for (const size_t i : reflecting) replay_draw(i, prepared.draws[i].reflect_pipeline);
      }
    }
    if (with_motion) {
      cmd.ProfileRegion("motion vectors");
      cmd.Barrier(target.depth->texture, nrhi::ResourceState::kDepthWrite,
                  nrhi::ResourceState::kPixelShaderResource);
      cmd.FlushBarriers();
      motion_drawn_ = DrawCameraMotion(device, cmd, prepared, target.depth->view);
      if (motion_drawn_ && !prepared.moving.empty()) {
        nrhi::Texture* image = motion_.Image().texture;
        cmd.Barrier(image, nrhi::ResourceState::kPixelShaderResource,
                    nrhi::ResourceState::kRenderTarget);
        cmd.FlushBarriers();
        bind_images(image, nullptr);
        for (size_t m = 0; m < prepared.moving.size(); ++m) {
          const uint32_t i = prepared.moving[m];
          nrhi::Pipeline* pipeline = MotionPipelineFor(device, chunk.draws[i]);
          if (!pipeline) continue;
          cmd.SetConstantBuffer(kParamEarlierConstants, constants,
                                EarlierConstantsOffset(chunk) + m * kVertexConstantBytes);
          replay_draw(i, pipeline, target.depth->view);
        }
        cmd.Barrier(image, nrhi::ResourceState::kRenderTarget,
                    nrhi::ResourceState::kPixelShaderResource);
      }
      cmd.Barrier(target.depth->texture, nrhi::ResourceState::kPixelShaderResource,
                  nrhi::ResourceState::kDepthWrite);
      cmd.FlushBarriers();
    }
    if (CurrentAmbientOcclusion() != AmbientOcclusion::kOff) {
      cmd.ProfileRegion("ambient occlusion");
      DrawAmbientOcclusion(device, cmd, target, chunk);
    }
  }
  if (prepared.world_pass) cmd.ProfileRegion("world resolve");
  if (target.color && !prepared.drops_result) Resolve(device, cmd, target, chunk.resolve, pass);
}

void ScenePass::EnlargeEmulated(const rex::gpu::NativeOutputContext& context) {
  const uint32_t width = context.emulated_width;
  const uint32_t height = context.emulated_height;
  if (width == context.guest_output_width && height == context.guest_output_height) return;
  nrhi::Device& device = *context.device;
  nrhi::Cmd& cmd = *context.cmd;
  nrhi::Texture* output = context.guest_output;
  if (emulated_ && (emulated_->width() != width || emulated_->height() != height)) {
    device.DestroyDeferred(emulated_view_);
    device.DestroyDeferred(emulated_);
    emulated_ = nullptr;
  }
  if (!emulated_) {
    nrhi::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = output->format();
    desc.usage = nrhi::kTextureUsageRenderTarget;
    desc.initial_state = nrhi::ResourceState::kPixelShaderResource;
    emulated_ = device.CreateTexture(desc);
    if (!emulated_) return;
    emulated_view_ = device.CreateTextureView(emulated_, nrhi::TextureViewDesc{});
  }
  // Out of the corner first: the output can't be read while it's drawn to.
  nrhi::TextureView* corner = device.CreateTextureView(output, nrhi::TextureViewDesc{});
  cmd.Barrier(output, nrhi::ResourceState::kGuestOutput,
              nrhi::ResourceState::kPixelShaderResource);
  cmd.Barrier(emulated_, nrhi::ResourceState::kPixelShaderResource,
              nrhi::ResourceState::kRenderTarget);
  cmd.FlushBarriers();
  cmd.SetRenderTargets(emulated_, nullptr);
  Copy(device, cmd, corner, emulated_->format(), CopyKind::kSamePixels, width, height);
  cmd.Barrier(emulated_, nrhi::ResourceState::kRenderTarget,
              nrhi::ResourceState::kPixelShaderResource);
  cmd.Barrier(output, nrhi::ResourceState::kPixelShaderResource,
              nrhi::ResourceState::kRenderTarget);
  cmd.FlushBarriers();
  cmd.SetRenderTargets(output, nullptr);
  Copy(device, cmd, emulated_view_, output->format(), CopyKind::kResize,
       context.guest_output_width, context.guest_output_height);
  cmd.Barrier(output, nrhi::ResourceState::kRenderTarget, nrhi::ResourceState::kGuestOutput);
  cmd.FlushBarriers();
  device.DestroyDeferred(corner);
}

// Resizes the frame's final image to the presented output. Frames without a
// 3D scene (loading screens) have none and keep the emulated image.
void ScenePass::Show(const rex::gpu::NativeOutputContext& context) {
  nrhi::Device& device = *context.device;
  nrhi::Cmd& cmd = *context.cmd;
  // Without vectors nothing would blend the shifts away; the last picture tells
  // whether there are any.
  const bool upscale = UsesTemporalUpscaling();
  const bool taa = !upscale && CurrentAntiAliasing() == AntiAliasing::kTaa;
  shift_ = {};
  if (upscale && motion_drawn_ && current_.width) {
    // The more it's enlarged, the more points of each pixel are needed.
    const uint32_t output_width =
        std::max(ScaledSize(kGameFrameWidth, output_scale_.x), context.guest_output_width);
    const float ratio = std::max(1.0f, float(output_width) / float(current_.width));
    shift_ = taa_.NextShift(uint32_t(std::ceil(TemporalAaPass::kShifts * ratio * ratio)));
  } else if (taa && motion_drawn_) {
    shift_ = taa_.NextShift();
  }
  // What blends pictures also blends away the dots of soft shadows, if they move.
  constexpr uint32_t kShadowNoises = 32;
  shadow_noise_ = (upscale || taa) && motion_drawn_ ? shadow_noise_ % kShadowNoises + 1 : 0;
  motion_drawn_ = false;
  for (const auto& chunk : current_.chunks) DrawChunk(device, cmd, *chunk);
  shown_ = true;
  cmd.ProfileRegion("output: TAA, upscaling, sharpening");
  if (current_.image) {
    nrhi::TextureView* ramp = GammaRampFor(context);
    nrhi::Texture* output = context.guest_output;
    const uint32_t width = context.guest_output_width;
    const uint32_t height = context.guest_output_height;
    nrhi::TextureView* image = current_.image;
    if (taa && motion_drawn_) {
      nrhi::TextureView* blended = taa_.Blend(device, cmd, image, motion_.Image().view,
                                              current_.width, current_.height, shift_);
      if (blended) image = blended;
    } else {
      taa_.Forget();
    }
    bool output_size = current_.width == width && current_.height == height;
    bool enlarged = false;
    if (nrhi::TextureView* upscaled =
            upscale ? UpscaleFromSeveral(device, cmd, image, width, height) : nullptr) {
      image = upscaled;
      enlarged = true;
      output_size = ScaledSize(kGameFrameWidth, output_scale_.x) <= width &&
                    ScaledSize(kGameFrameHeight, output_scale_.y) <= height;
    }
    // Sharpening comes last. It would bring out the blocks that a plain stretch leaves
    // on edges, so with it a smaller picture is always enlarged by FSR1.
    // So is one that FSR 3 or DLSS can't do.
    const float sharpening = Sharpening();
    if (!enlarged && (CurrentUpscaling() != Upscaling::kGame || sharpening > 0.0f) &&
        (current_.width < width || current_.height < height)) {
      nrhi::TextureView* upscaled = fsr1_.Upscale(device, cmd, image, current_.width,
                                                  current_.height, width, height);
      if (upscaled) image = upscaled, output_size = true;
    }
    if (sharpening > 0.0f) {
      nrhi::TextureView* resized =
          output_size ? image : CopyInto(resized_, device, cmd, image, width, height);
      nrhi::TextureView* sharpened =
          resized ? sharpen_.Sharpen(device, cmd, resized, width, height, sharpening) : nullptr;
      if (sharpened) image = sharpened;
    }
    cmd.Barrier(output, nrhi::ResourceState::kGuestOutput, nrhi::ResourceState::kRenderTarget);
    cmd.FlushBarriers();
    cmd.SetRenderTargets(output, nullptr);
    Copy(device, cmd, image, output->format(), CopyKind::kPresent, width, height, ramp);
    cmd.Barrier(output, nrhi::ResourceState::kRenderTarget, nrhi::ResourceState::kGuestOutput);
    cmd.FlushBarriers();
  }
  cmd.ProfileRegion(nullptr);
}

nrhi::TextureView* ScenePass::UpscaleFromSeveral(nrhi::Device& device, nrhi::Cmd& cmd,
                                                 nrhi::TextureView* picture, uint32_t width,
                                                 uint32_t height) {
  TemporalUpscaleInput input;
  if (motion_drawn_) {
    input.width = current_.width;
    input.height = current_.height;
    // The game's picture is stored with red and blue swapped, which only our view of it
    // puts right. FSR and DLSS read what is stored.
    input.color = CopyInto(upscale_color_, device, cmd, picture, input.width, input.height);
    input.motion = motion_.Image().view;
    input.depth =
        upscale_depth_.Draw(device, cmd, input.motion, input.width, input.height, depth_range_);
  }
  if (!input.color || !input.depth) {
    fsr3_.Forget();
    dlss_.Forget();
    return nullptr;
  }
  // They can't make it smaller.
  input.output_width =
      std::max({input.width, width, ScaledSize(kGameFrameWidth, output_scale_.x)});
  input.output_height =
      std::max({input.height, height, ScaledSize(kGameFrameHeight, output_scale_.y)});
  input.shift = shift_;
  input.world = depth_range_;
  if (CurrentUpscaling() == Upscaling::kDlss) {
    fsr3_.Forget();
    return dlss_.Upscale(device, cmd, input);
  }
  dlss_.Forget();
  return fsr3_.Upscale(device, cmd, input);
}

nrhi::TextureView* ScenePass::CopyInto(EffectImage& image, nrhi::Device& device, nrhi::Cmd& cmd,
                                       nrhi::TextureView* source, uint32_t width,
                                       uint32_t height) {
  constexpr nrhi::Format kFormat = nrhi::Format::kR10G10B10A2_UNORM;
  if (!image.Resize(device, width, height, kFormat)) return nullptr;
  cmd.Barrier(image.texture, nrhi::ResourceState::kPixelShaderResource,
              nrhi::ResourceState::kRenderTarget);
  cmd.FlushBarriers();
  cmd.SetRenderTargets(image.texture, nullptr);
  Copy(device, cmd, source, kFormat, CopyKind::kResize, width, height);
  cmd.Barrier(image.texture, nrhi::ResourceState::kRenderTarget,
              nrhi::ResourceState::kPixelShaderResource);
  cmd.FlushBarriers();
  return image.view;
}

static std::atomic<uint32_t> g_visible_sea_pixels{0};

uint32_t VisibleSeaPixels() { return g_visible_sea_pixels; }

void ScenePass::FinishFrame(nrhi::Device& device) {
  IdleFrame(device);
  const Scale scale = ScaleOf(PassSize::kScreen);
  g_visible_sea_pixels = uint32_t(float(device.LastPixelCount()) / (scale.x * scale.y));
  UpdateScale(device);
  UpdateShadowQuality(device);
  UpdateFiltering(device);
}

void ScenePass::DropFrame() {
  building_ = {};
  current_ = {};
  previous_ = {};
  matched_ = false;
  ForgetPictures();
  world_drawn_ = false;
  world_copied_ = false;
}

void ScenePass::IdleFrame(nrhi::Device& device) {
  ++frame_;
  EndFrame(device);
}

void ScenePass::EndFrame(nrhi::Device& device) {
  // Drop guest buffers unused for a while (streamed-out geometry).
  constexpr uint64_t kUnusedFrames = 120;
  for (auto it = guest_indices_.begin(); it != guest_indices_.end();) {
    if (frame_ - it->second.last_used_frame > kUnusedFrames) {
      index_memory_.Free(it->second.piece);
      it = guest_indices_.erase(it);
    } else {
      ++it;
    }
  }
  FreeReleased(device);
  textures_.EndFrame(device);
  resolved_textures_.EndFrame(device);
}

}  // namespace moto::native

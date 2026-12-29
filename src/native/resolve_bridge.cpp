// Native renderer: bridge to textures the emulated renderer produced.
// See resolve_bridge.h.

#include "native/resolve_bridge.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <mutex>
#include <span>

#include <rex/hash.h>
#include <rex/logging/log_category.h>
#include <rex/xenos/fetch.h>
#include <rex/xenos/texture.h>

#include "avatar/xe_compat.h"
#include "native/ui_textures.h"
#include "native/release_queue.h"

namespace moto::native {
namespace {

namespace nrhi = rex::gpu::nrhi;
namespace xenos = rex::xenos;

constexpr uint32_t kTextureFetchConstantOffset = 0x1C;  // in texture objects

// GPU virtual address to physical (the 0xE0000000 range is offset by 4 KB).
uint32_t ToPhysical(uint32_t address) {
  return (address & 0x1FFFFFFF) + ((((address >> 20) & 0xFFF) + 0x200) & 0x1000);
}

std::mutex g_resolve_mutex;
std::unordered_map<uint32_t, uint64_t> g_resolve_counts;  // physical base -> count

// What guest RAM held where a texture was resolved to. Resolves never reach guest RAM, so once it
// holds something else, the game has loaded another texture there.
struct ResolvedMemory {
  uint32_t size = 0;
  uint64_t sample_hash = 0;
};
std::unordered_map<uint32_t, ResolvedMemory> g_resolved_memory;  // by physical base

// Hash of a few values spread over the memory: enough to tell two textures apart.
uint64_t SampleHash(uint32_t physical_base, uint32_t size) {
  constexpr uint32_t kSamples = 32;
  std::array<uint64_t, kSamples> samples{};
  const auto* memory =
      xe::guest_address_space().TranslatePhysical<const uint8_t*>(physical_base);
  const uint32_t step = size / kSamples & ~7u;
  if (!memory || !step) return 0;
  for (uint32_t i = 0; i < kSamples; ++i) {
    std::memcpy(&samples[i], memory + size_t(i) * step, sizeof(samples[i]));
  }
  return rex::HashXXH3(std::span<const uint8_t>(
      reinterpret_cast<const uint8_t*>(samples.data()), sizeof(samples)));
}

// Formats the untile shader decodes (FORMAT_* in the shader below).
// The game also renders compressed textures: it draws DXT1 blocks into a
// 16:16:16:16 target (one 8-byte block per pixel) and samples the memory as
// DXT1, so DXT1 is decoded here too.
enum class Decode : uint32_t {
  k8 = 0,
  k8_8 = 1,
  k8_8_8_8 = 2,
  k32Float = 3,
  k16x4 = 4,
  kDxt1 = 5,
  k2_10_10_10 = 6,
  k16x4Float = 7,
  kDepth24 = 8,       // 24-bit unorm depth over 8 stencil bits
  kDepth24Float = 9,  // 20e4 float depth over 8 stencil bits
};

bool DecodeFor(xenos::TextureFormat format, Decode& decode, nrhi::Format& native) {
  switch (format) {
    case xenos::TextureFormat::k_8:
      decode = Decode::k8, native = nrhi::Format::kR8_UNORM;
      return true;
    case xenos::TextureFormat::k_8_8:
      decode = Decode::k8_8, native = nrhi::Format::kR8G8_UNORM;
      return true;
    case xenos::TextureFormat::k_8_8_8_8:
      decode = Decode::k8_8_8_8, native = nrhi::Format::kR8G8B8A8_UNORM;
      return true;
    case xenos::TextureFormat::k_32_FLOAT:
      decode = Decode::k32Float, native = nrhi::Format::kR32_FLOAT;
      return true;
    case xenos::TextureFormat::k_16_16_16_16:
      decode = Decode::k16x4, native = nrhi::Format::kR16G16B16A16_FLOAT;
      return true;
    case xenos::TextureFormat::k_DXT1:
      decode = Decode::kDxt1, native = nrhi::Format::kR8G8B8A8_UNORM;
      return true;
    case xenos::TextureFormat::k_2_10_10_10:
    case xenos::TextureFormat::k_2_10_10_10_AS_16_16_16_16:
      decode = Decode::k2_10_10_10, native = nrhi::Format::kR16G16B16A16_FLOAT;
      return true;
    case xenos::TextureFormat::k_16_16_16_16_FLOAT:
      decode = Decode::k16x4Float, native = nrhi::Format::kR16G16B16A16_FLOAT;
      return true;
    case xenos::TextureFormat::k_24_8:
      decode = Decode::kDepth24, native = nrhi::Format::kR32_FLOAT;
      return true;
    case xenos::TextureFormat::k_24_8_FLOAT:
      decode = Decode::kDepth24Float, native = nrhi::Format::kR32_FLOAT;
      return true;
    default:
      return false;
  }
}

// Untiles one texture level from the emulated GPU memory into a render
// target of the same size, one pixel per texel. Signed components and the
// exponent bias are applied here, so the native formats hold final values
// (signed 8-bit textures land in UNORM targets clamped to 0..1, none seen yet).
constexpr char kUntileHlsl[] = R"(
cbuffer Params : register(b0) {
  uint base;        // physical byte address of the texture
  uint pitch;       // row pitch in blocks
  uint flags;       // bit 0 tiled, bits 1-2 endian, bits 4-7 decode, bits 8-15 signs
  int exp_adjust;   // components are scaled by 2^exp_adjust
};
ByteAddressBuffer memory : register(t0);

float4 VsMain(uint id : SV_VertexID) : SV_Position {
  float2 corner = float2((id << 1) & 2, id & 2);
  return float4(corner * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

// rex::xenos::GetTiledOffset2D.
int TiledOffset2D(int x, int y, uint row_pitch, uint bpb_log2) {
  row_pitch = (row_pitch + 31) & ~31u;
  int macro = ((x >> 5) + (y >> 5) * int(row_pitch >> 5)) << (bpb_log2 + 7);
  int micro = ((x & 7) + ((y & 0xE) << 2)) << bpb_log2;
  int offset = macro + ((micro & ~0xF) << 1) + (micro & 0xF) + ((y & 1) << 4);
  return ((offset & ~0x1FF) << 3) + ((y & 16) << 7) + ((offset & 0x1C0) << 2) +
         (((((y & 8) >> 2) + (x >> 3)) & 3) << 6) + (offset & 0x3F);
}

uint Swap(uint value, uint endian) {
  if (endian == 1) return ((value & 0x00FF00FFu) << 8) | ((value >> 8) & 0x00FF00FFu);
  if (endian == 2) return (value >> 24) | ((value >> 8) & 0xFF00u) | ((value << 8) & 0xFF0000u) | (value << 24);
  if (endian == 3) return (value >> 16) | (value << 16);
  return value;
}

// One fixed-point component: sign mode 1 = signed, 2 = unsigned biased.
float Fixed(uint bits, uint width, uint sign) {
  float max_value = float((1u << width) - 1u);
  if (sign == 1) {
    int value = int(bits << (32 - width)) >> (32 - width);
    return max(float(value) / float((1u << (width - 1)) - 1u), -1.0);
  }
  float value = float(bits) / max_value;
  return sign == 2 ? value * 2.0 - 1.0 : value;
}

float3 Color565(uint c) {
  return float3((c >> 11) & 31, (c >> 5) & 63, c & 31) / float3(31.0, 63.0, 31.0);
}

// One texel of a DXT1 (BC1) block: words = the block's two dwords.
float4 Dxt1Texel(uint2 words, uint texel) {
  uint c0 = words.x & 0xFFFF, c1 = words.x >> 16;
  uint code = (words.y >> (texel * 2)) & 3;
  float3 a = Color565(c0), b = Color565(c1);
  if (code == 0) return float4(a, 1.0);
  if (code == 1) return float4(b, 1.0);
  if (c0 > c1) return float4(code == 2 ? (2.0 * a + b) / 3.0 : (a + 2.0 * b) / 3.0, 1.0);
  return code == 2 ? float4((a + b) * 0.5, 1.0) : float4(0.0, 0.0, 0.0, 0.0);
}

float4 PsMain(float4 position : SV_Position) : SV_Target {
  int x = int(position.x), y = int(position.y);
  uint decode = (flags >> 4) & 15;
  uint bpb_log2 = decode == 0 ? 0 : decode == 1 ? 1 : (decode == 4 || decode == 5 || decode == 7) ? 3 : 2;
  uint endian = (flags >> 1) & 3;
  if (decode == 5) {  // DXT1: addresses are per 4x4 block
    int bx = x >> 2, by = y >> 2;
    uint block = base + ((flags & 1) ? uint(TiledOffset2D(bx, by, pitch, 3))
                                     : (uint(by) * pitch + uint(bx)) << 3);
    uint2 words = uint2(Swap(memory.Load(block), endian), Swap(memory.Load(block + 4), endian));
    return Dxt1Texel(words, uint((y & 3) * 4 + (x & 3)));
  }
  uint offset = (flags & 1) ? uint(TiledOffset2D(x, y, pitch, bpb_log2))
                            : (uint(y) * pitch + uint(x)) << bpb_log2;
  uint address = base + offset;
  uint word = Swap(memory.Load(address & ~3u), endian);
  uint signs = flags >> 8;
  float scale = exp2(float(exp_adjust));
  float4 result = float4(0.0, 0.0, 0.0, 1.0);
  if (decode == 0) {
    result.x = Fixed((word >> ((address & 3) * 8)) & 0xFF, 8, signs & 3);
  } else if (decode == 1) {
    uint half_word = (word >> ((address & 2) * 8)) & 0xFFFF;
    result.xy = float2(Fixed(half_word & 0xFF, 8, signs & 3), Fixed(half_word >> 8, 8, (signs >> 2) & 3));
  } else if (decode == 2) {
    result = float4(Fixed(word & 0xFF, 8, signs & 3), Fixed((word >> 8) & 0xFF, 8, (signs >> 2) & 3),
                    Fixed((word >> 16) & 0xFF, 8, (signs >> 4) & 3), Fixed(word >> 24, 8, (signs >> 6) & 3));
  } else if (decode == 3) {
    return float4(asfloat(word), 0.0, 0.0, 1.0);
  } else if (decode == 6) {
    result = float4(Fixed(word & 0x3FF, 10, signs & 3), Fixed((word >> 10) & 0x3FF, 10, (signs >> 2) & 3),
                    Fixed((word >> 20) & 0x3FF, 10, (signs >> 4) & 3), Fixed(word >> 30, 2, (signs >> 6) & 3));
  } else if (decode == 8) {
    return float4(float(word >> 8) / 16777215.0, 0.0, 0.0, 1.0);
  } else if (decode == 9) {
    uint depth = word >> 8, exponent = depth >> 20, mantissa = depth & 0xFFFFF;
    float value = exponent ? (1.0 + float(mantissa) / 1048576.0) * exp2(float(exponent) - 15.0)
                           : float(mantissa) / 1048576.0 * exp2(-14.0);
    return float4(value, 0.0, 0.0, 1.0);
  } else if (decode == 7) {
    uint high = Swap(memory.Load(address + 4), endian);
    result = f16tof32(uint4(word, word >> 16, high, high >> 16));
  } else {
    uint high = Swap(memory.Load(address + 4), endian);
    result = float4(Fixed(word & 0xFFFF, 16, signs & 3), Fixed(word >> 16, 16, (signs >> 2) & 3),
                    Fixed(high & 0xFFFF, 16, (signs >> 4) & 3), Fixed(high >> 16, 16, (signs >> 6) & 3));
  }
  return result * scale;
}
)";

struct UntileConstants {
  uint32_t base;
  uint32_t pitch;
  uint32_t flags;
  int32_t exp_adjust;
};
constexpr uint32_t kParamConstants = 0;
constexpr uint32_t kParamMemory = 1;

}  // namespace

static bool ReadTextureInfo(uint32_t texture_object, xenos::TextureInfo& info) {
  xenos::TextureFetch f;
  for (uint32_t i = 0; i < 6; ++i) {
    const uint32_t dword = xe::load_and_swap<uint32_t>(
        xe::GuestPointer(texture_object + kTextureFetchConstantOffset + i * 4));
    std::memcpy(reinterpret_cast<uint8_t*>(&f) + i * 4, &dword, sizeof(dword));
  }
  return xenos::TextureInfo::FromFetchConstant(f, &info);
}

// The GPU reports the address it wrote to, and counts are compared with its own: smaller
// levels lie one after the other at the texture's second address.
static uint32_t LevelAddress(const xenos::TextureInfo& info, uint32_t base, uint32_t level) {
  if (!level) return base;
  const xenos::FormatInfo* format = info.GetFormatInfo();
  uint32_t address = info.memory.mip_address;
  for (uint32_t above = 1; above < level; ++above) {
    const auto blocks = [&](uint32_t texels, uint32_t block) {
      const uint32_t count = (std::max((texels + 1) >> above, 1u) + block - 1) / block;
      return (count + 31) & ~31u;  // tiles are 32 blocks wide
    };
    const uint32_t bytes = blocks(info.width_minus_1, format->block_width) *
                           blocks(info.height_minus_1, format->block_height) *
                           format->GetBytesPerBlock();
    address += (bytes + 0xFFF) & ~0xFFFu;
  }
  return address;
}

uint32_t NoteResolveDestination(uint32_t texture_object, uint32_t level) {
  const uint32_t fetch1 = xe::load_and_swap<uint32_t>(
      xe::GuestPointer(texture_object + kTextureFetchConstantOffset + 4));
  const uint32_t base = ToPhysical(fetch1 & 0xFFFFF000u);
  xenos::TextureInfo info;
  const bool known = ReadTextureInfo(texture_object, info);
  std::lock_guard<std::mutex> lock(g_resolve_mutex);
  ++g_resolve_counts[known ? LevelAddress(info, base, level) : base];
  if (known) {
    const uint32_t size = info.memory.base_size;
    g_resolved_memory[base] = {size, SampleHash(base, size)};
  }
  return base;
}

bool HoldsResolve(uint32_t physical_base) {
  std::lock_guard<std::mutex> lock(g_resolve_mutex);
  const auto it = g_resolved_memory.find(physical_base);
  return it != g_resolved_memory.end() &&
         it->second.sample_hash == SampleHash(physical_base, it->second.size);
}

uint64_t ResolveCount(uint32_t physical_base) {
  std::lock_guard<std::mutex> lock(g_resolve_mutex);
  auto it = g_resolve_counts.find(physical_base);
  return it == g_resolve_counts.end() ? 0 : it->second;
}

bool ResolvedTextureCache::Init(nrhi::Device& device) {
  nrhi::BindingLayoutDesc desc;
  desc.params[kParamConstants].kind = nrhi::BindingParamKind::kConstants;
  desc.params[kParamConstants].count = sizeof(UntileConstants) / 4;
  desc.params[kParamMemory].kind = nrhi::BindingParamKind::kBufferSrv;
  desc.param_count = 2;
  desc.allow_input_layout = false;
  layout_ = device.CreateBindingLayout(desc);

  nrhi::ShaderDesc vs_desc;
  vs_desc.stage = nrhi::ShaderStage::kVertex;
  vs_desc.name = "untile_vs";
  vs_desc.hlsl_source = kUntileHlsl;
  vs_desc.entry_point = "VsMain";
  nrhi::ShaderDesc ps_desc = vs_desc;
  ps_desc.stage = nrhi::ShaderStage::kPixel;
  ps_desc.name = "untile_ps";
  ps_desc.entry_point = "PsMain";
  vs_ = device.CreateShader(vs_desc);
  ps_ = device.CreateShader(ps_desc);
  return layout_ && vs_ && ps_ && device.GuestGpuMemory();
}

nrhi::Pipeline* ResolvedTextureCache::PipelineFor(nrhi::Device& device, nrhi::Format format) {
  auto it = pipelines_.find(uint32_t(format));
  if (it != pipelines_.end()) return it->second;
  nrhi::GraphicsPipelineDesc desc;
  desc.layout = layout_;
  desc.vs = vs_;
  desc.ps = ps_;
  desc.rtv_format = format;
  nrhi::Pipeline* pipeline = device.CreateGraphicsPipeline(desc);
  pipelines_.emplace(uint32_t(format), pipeline);
  return pipeline;
}

nrhi::TextureView* ResolvedTextureCache::Get(nrhi::Device& device, nrhi::Cmd& cmd,
                                             const uint32_t fetch[6], nrhi::Texture** texture) {
  xenos::TextureFetch f;
  std::memcpy(&f, fetch, sizeof(f));
  if (f.dimension != xenos::DataDimension::k2DOrStacked || f.stacked) return nullptr;
  xenos::TextureInfo info;
  Decode decode;
  nrhi::Format format;
  if (!xenos::TextureInfo::FromFetchConstant(f, &info) || !DecodeFor(info.format, decode, format)) {
    return nullptr;
  }
  const uint64_t resolve_count = ResolveCount(info.memory.base_address);
  if (!resolve_count) return nullptr;
  nrhi::Pipeline* pipeline = PipelineFor(device, format);
  nrhi::Buffer* memory = device.GuestGpuMemory();
  if (!pipeline || !memory) return nullptr;

  const uint64_t key =
      rex::HashXXH3(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(fetch), 24));
  Entry& entry = entries_[key];
  entry.last_used_frame = frame_;
  // The game records a resolve before the emulated GPU executes it, so the
  // data lands a frame or two later: keep untiling for a few frames after
  // each new resolve.
  constexpr uint64_t kResolveLatencyFrames = 4;
  if (entry.resolve_count != resolve_count) {
    entry.resolve_count = resolve_count;
    entry.resolve_frame = frame_;
  }
  if (texture) *texture = entry.texture;
  if (entry.view && frame_ - entry.resolve_frame > kResolveLatencyFrames) return entry.view;

  const uint32_t width = info.width_minus_1 + 1;
  const uint32_t height = info.height_minus_1 + 1;
  if (!entry.texture) {
    nrhi::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = format;
    desc.usage = nrhi::kTextureUsageRenderTarget;
    desc.initial_state = nrhi::ResourceState::kRenderTarget;
    entry.texture = device.CreateTexture(desc);
    if (!entry.texture) return nullptr;
    if (texture) *texture = entry.texture;
    nrhi::TextureViewDesc view_desc;
    for (int i = 0; i < 4; ++i) view_desc.swizzle[i] = NativeSwizzle((f.swizzle >> (i * 3)) & 7, f.format);
    entry.view = device.CreateTextureView(entry.texture, view_desc);
  } else {
    cmd.Barrier(entry.texture, nrhi::ResourceState::kPixelShaderResource,
                nrhi::ResourceState::kRenderTarget);
  }

  UntileConstants constants;
  constants.base = info.memory.base_address;
  constants.pitch = info.extent.block_pitch_h;
  constants.flags = (info.is_tiled ? 1u : 0u) | (uint32_t(info.endianness) << 1) |
                    (uint32_t(decode) << 4) | (((fetch[0] >> 2) & 0xFF) << 8);
  constants.exp_adjust = f.exp_adjust;

  cmd.PrepareGuestGpuMemoryRead();
  cmd.FlushBarriers();
  cmd.SetRenderTargets(entry.texture, nullptr);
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
  cmd.SetRootConstants(kParamConstants, sizeof(constants) / 4, &constants, 0);
  cmd.SetBufferSrv(kParamMemory, memory, 0);
  cmd.SetPrimitiveTopology(nrhi::PrimitiveTopology::kTriangleList);
  cmd.Draw(3, 0);
  cmd.Barrier(entry.texture, nrhi::ResourceState::kRenderTarget,
              nrhi::ResourceState::kPixelShaderResource);
  cmd.FlushBarriers();
  return entry.view;
}

void ResolvedTextureCache::EndFrame(nrhi::Device& device) {
  constexpr uint64_t kUnusedFrames = 300;
  for (auto it = entries_.begin(); it != entries_.end();) {
    if (frame_ - it->second.last_used_frame > kUnusedFrames) {
      ReleaseLater(it->second.view);
      ReleaseLater(it->second.texture);
      it = entries_.erase(it);
    } else {
      ++it;
    }
  }
  ++frame_;
}

}  // namespace moto::native

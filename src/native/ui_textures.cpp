// Native renderer: guest texture cache. See ui_textures.h.

#include "native/ui_textures.h"
#include "native/parallel.h"
#include "native/release_queue.h"
#include "native/title_logo.h"
#include "native/work_timer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

#include <rex/hash.h>
#include <rex/logging/log_category.h>
#include <rex/xenos/fetch.h>
#include <rex/xenos/texture.h>

#include "avatar/xe_compat.h"

namespace moto::native {
namespace {

namespace nrhi = rex::gpu::nrhi;
namespace xenos = rex::xenos;

// Textures unused this many frames are freed.
constexpr uint64_t kEvictAfterFrames = 300;

nrhi::Format NativeFormat(xenos::TextureFormat format) {
  switch (format) {
    case xenos::TextureFormat::k_8:
    case xenos::TextureFormat::k_8_A:
    case xenos::TextureFormat::k_8_B:
      return nrhi::Format::kR8_UNORM;
    case xenos::TextureFormat::k_8_8:
      return nrhi::Format::kR8G8_UNORM;
    case xenos::TextureFormat::k_8_8_8_8:
      return nrhi::Format::kR8G8B8A8_UNORM;
    case xenos::TextureFormat::k_5_6_5:
      return nrhi::Format::kB5G6R5_UNORM;
    case xenos::TextureFormat::k_DXT1:
      return nrhi::Format::kBC1_UNORM;
    case xenos::TextureFormat::k_DXT2_3:
      return nrhi::Format::kBC2_UNORM;
    case xenos::TextureFormat::k_DXT4_5:
      return nrhi::Format::kBC3_UNORM;
    case xenos::TextureFormat::k_DXN:  // two-channel normal maps, same blocks as BC5
      return nrhi::Format::kBC5_UNORM;
    case xenos::TextureFormat::k_DXT5A:  // one channel, same blocks as BC4
      return nrhi::Format::kBC4_UNORM;
    case xenos::TextureFormat::k_32_FLOAT:  // 3D pass: terrain heightfields
      return nrhi::Format::kR32_FLOAT;
    case xenos::TextureFormat::k_32_32_FLOAT:
      return nrhi::Format::kR32G32_FLOAT;
    default:
      return nrhi::Format::kUnknown;
  }
}

xenos::TextureFetch ToFetch(const uint32_t fetch[6]) {
  xenos::TextureFetch result;
  std::memcpy(&result, fetch, sizeof(result));
  return result;
}

// Xbox swizzle (3 bits per channel: X Y Z W 0 1) to the native view swizzle.
// Channels the format stores. Xenos repeats the last stored channel into the
// missing ones (one channel reads RRRR, two read RGGG, 5:6:5 reads RGBB), as
// Xenia's host swizzles do; reading 0 or 1 there instead breaks masks.
uint32_t StoredChannels(xenos::TextureFormat format) {
  switch (format) {
    case xenos::TextureFormat::k_8:
    case xenos::TextureFormat::k_8_A:
    case xenos::TextureFormat::k_8_B:
    case xenos::TextureFormat::k_DXT5A:
    case xenos::TextureFormat::k_32_FLOAT:
      return 1;
    case xenos::TextureFormat::k_8_8:
    case xenos::TextureFormat::k_DXN:
    case xenos::TextureFormat::k_32_32_FLOAT:
      return 2;
    case xenos::TextureFormat::k_5_6_5:
      return 3;
    default:
      return 4;
  }
}

uint32_t Log2(uint32_t value) {
  uint32_t log = 0;
  while ((1u << (log + 1)) <= value) ++log;
  return log;
}

// Texture addresses are GPU physical addresses, not game (virtual) addresses.
const uint8_t* PhysicalPointer(uint32_t address) {
  return xe::guest_address_space().TranslatePhysical<const uint8_t*>(address);
}

// Bytes of guest memory the base level spans. TextureInfo's base_size counts
// only the visible block rows, but a level can reach further:
// - Tiled textures are stored in whole 32x32-block tiles, so even a 256x1
//   gradient is spread over 8 of them.
// - 3D texture slices are padded to 32 rows (4 slices deep when tiled).
// - A base level small enough to be packed sits at an offset inside a whole
//   32x32-block tile (a 2048x1 gradient starts at block row 4).
uint32_t BaseLevelBytes(const xenos::TextureInfo& info) {
  const bool volume = info.dimension == xenos::DataDimension::k3D;
  if (!volume && !info.is_tiled && !info.has_packed_mips) return info.memory.base_size;
  const xenos::TextureExtent extent = info.GetMipExtent(0, true);
  uint32_t depth = info.depth_or_array_size_minus_1 + 1;
  if (volume && info.is_tiled) {
    depth = (depth + xenos::kTextureTileDepth - 1) & ~(xenos::kTextureTileDepth - 1);
  }
  const uint32_t bytes =
      extent.block_pitch_h * extent.block_pitch_v * depth * info.GetFormatInfo()->GetBytesPerBlock();
  return std::max(bytes, info.memory.base_size);
}

// Base level and mip levels (the game may rewrite either).
uint64_t HashGuestMemory(const xenos::TextureInfo& info) {
  const uint8_t* data = PhysicalPointer(info.memory.base_address);
  uint64_t hash = rex::HashXXH3(std::span<const uint8_t>(data, BaseLevelBytes(info)));
  if (info.memory.mip_address && info.memory.mip_size) {
    const uint8_t* mips = PhysicalPointer(info.memory.mip_address);
    hash ^= rex::HashXXH3(std::span<const uint8_t>(mips, info.memory.mip_size)) * 31;
  }
  return hash;
}

// 64 bytes out of every KB (every 4 KB of large textures): notices other contents, but
// maybe not a small change.
uint64_t HashGuestMemorySample(const xenos::TextureInfo& info) {
  constexpr size_t kSample = 64, kLarge = 64 * 1024;
  uint64_t hash = 0;
  const auto add = [&hash](const uint8_t* data, size_t size) {
    // Each sample waits for memory: large textures would take most of the time.
    const size_t apart = size > kLarge ? 4096 : 1024;
    for (size_t at = 0; at + kSample <= size; at += apart) {
      hash = hash * 31 + rex::HashXXH3(std::span<const uint8_t>(data + at, kSample));
    }
  };
  add(PhysicalPointer(info.memory.base_address), BaseLevelBytes(info));
  if (info.memory.mip_address) {
    add(PhysicalPointer(info.memory.mip_address), info.memory.mip_size);
  }
  return hash;
}

// A guest memory range copied out and swapped to little-endian words first:
// the swap works on the memory's own 16/32-bit words, which don't line up
// with texels for 8-bit formats once untiled.
struct SwappedRange {
  uint32_t address = 0;
  std::vector<uint8_t> bytes;  // keeps its memory from one texture to the next

  void Load(uint32_t guest_address, uint32_t size, xenos::Endian endian) {
    address = guest_address;
    bytes.resize(size);
    if (!size) return;
    const uint8_t* guest = PhysicalPointer(guest_address);
    if (endian != xenos::Endian::kNone) {
      xenos::CopySwapBlock(endian, bytes.data(), guest, size);
    } else {
      std::memcpy(bytes.data(), guest, size);
    }
  }
};

// One level's location in guest memory and its size in blocks.
struct GuestLevel {
  uint32_t address;            // start of the level (or its packed tile)
  uint32_t offset_x, offset_y; // blocks into a packed tile
  uint32_t pitch;              // row pitch in blocks, with padding
  uint32_t blocks_x, blocks_y; // the level's own size in blocks
  uint32_t depth = 1;          // slices (3D textures)
  uint32_t pitch_v = 0;        // block rows per slice, with padding (3D)
};

// Where each block of a 32x32 tile lies from the tile's start. It's the same for
// every tile, so the emulator's routine isn't needed for each block.
constexpr uint32_t kTileBlocks = 32;
using TileOffsets = std::array<int32_t, kTileBlocks * kTileBlocks>;

const TileOffsets& TileOffsetsFor(uint32_t bytes_per_block_log2) {
  static const auto tables = [] {
    std::array<TileOffsets, 5> result;  // blocks of 1 to 16 bytes
    for (uint32_t log2 = 0; log2 < result.size(); ++log2) {
      for (uint32_t i = 0; i < result[log2].size(); ++i) {
        result[log2][i] = xenos::GetTiledOffset2D(int32_t(i % kTileBlocks),
                                                  int32_t(i / kTileBlocks), kTileBlocks, log2);
      }
    }
    return result;
  }();
  return tables[bytes_per_block_log2];
}

// Untiles (or copies linear rows of) one level into rows of row_pitch bytes,
// slice after slice for 3D textures. Blocks outside the source range are
// left black. The block size is a template parameter for speed: a scene has
// millions of blocks, and copying a fixed size takes a single instruction.
template <uint32_t bytes_per_block>
void CopyBlocks(const SwappedRange& source, const GuestLevel& level, bool tiled, uint8_t* out,
                uint32_t row_pitch) {
  const uint32_t bytes_per_block_log2 = Log2(bytes_per_block);
  const uint8_t* bytes = source.bytes.data();
  const int64_t last_offset = int64_t(source.bytes.size()) - bytes_per_block;
  const TileOffsets& tile_offsets = TileOffsetsFor(bytes_per_block_log2);
  const int64_t level_start = int64_t(level.address) - int64_t(source.address);
  const bool volume = level.depth > 1;
  for (uint32_t z = 0; z < level.depth; ++z) {
    for (uint32_t y = 0; y < level.blocks_y; ++y) {
      uint8_t* row = out + (size_t(z) * level.blocks_y + y) * row_pitch;
      int64_t tile_start = 0;  // of the tile that x is in
      for (uint32_t x = 0; x < level.blocks_x; ++x) {
        const int32_t sx = int32_t(x + level.offset_x), sy = int32_t(y + level.offset_y);
        int64_t offset;
        if (volume) {
          offset = tiled ? xenos::GetTiledOffset3D(sx, sy, int32_t(z), level.pitch, level.pitch_v,
                                                   bytes_per_block_log2)
                         : ((int64_t(z) * level.pitch_v + sy) * level.pitch + sx) * bytes_per_block;
        } else {
          if (tiled) {
            constexpr int32_t kInTile = kTileBlocks - 1;
            if (x == 0 || (sx & kInTile) == 0) {
              tile_start = xenos::GetTiledOffset2D(sx & ~kInTile, sy & ~kInTile, level.pitch,
                                                   bytes_per_block_log2);
            }
            offset = tile_start + tile_offsets[(sy & kInTile) * kTileBlocks + (sx & kInTile)];
          } else {
            offset = (int64_t(sy) * level.pitch + sx) * bytes_per_block;
          }
        }
        offset += level_start;
        uint8_t* block = row + size_t(x) * bytes_per_block;
        if (offset < 0 || offset > last_offset) {
          std::memset(block, 0, bytes_per_block);
        } else {
          std::memcpy(block, bytes + offset, bytes_per_block);
        }
      }
    }
  }
}

void CopyLevel(const SwappedRange& source, const GuestLevel& level, bool tiled,
               uint32_t bytes_per_block, uint8_t* out, uint32_t row_pitch) {
  switch (bytes_per_block) {
    case 1: return CopyBlocks<1>(source, level, tiled, out, row_pitch);
    case 2: return CopyBlocks<2>(source, level, tiled, out, row_pitch);
    case 4: return CopyBlocks<4>(source, level, tiled, out, row_pitch);
    case 8: return CopyBlocks<8>(source, level, tiled, out, row_pitch);
    case 16: return CopyBlocks<16>(source, level, tiled, out, row_pitch);
  }
}

}  // namespace

// Xenos swizzle values: 0-3 pick R, G, B, A; 4 is 0; 5 is 1.
nrhi::Swizzle NativeSwizzle(uint32_t xbox, xenos::TextureFormat format) {
  if (xbox <= 3) return static_cast<nrhi::Swizzle>(std::min(xbox, StoredChannels(format) - 1));
  return xbox == 5 ? nrhi::Swizzle::kOne : nrhi::Swizzle::kZero;
}


bool IsUiTextureSupported(const uint32_t fetch[6]) {
  const xenos::TextureFetch f = ToFetch(fetch);
  const bool is_2d = f.dimension == xenos::DataDimension::k2DOrStacked && !f.stacked;
  return (is_2d || f.dimension == xenos::DataDimension::kCube ||
          f.dimension == xenos::DataDimension::k3D) &&
         NativeFormat(f.format) != nrhi::Format::kUnknown && f.base_address != 0;
}

bool IsCubeTexture(const uint32_t fetch[6]) {
  return ToFetch(fetch).dimension == xenos::DataDimension::kCube;
}

bool IsVolumeTexture(const uint32_t fetch[6]) {
  return ToFetch(fetch).dimension == xenos::DataDimension::k3D;
}

nrhi::TextureView* UiTextureCache::Get(nrhi::Device& device, nrhi::Cmd& cmd,
                                       const uint32_t fetch[6]) {
  const uint64_t key =
      rex::HashXXH3(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(fetch), 24));
  Entry& entry = entries_[key];
  if (entry.last_used_frame != frame_) {
    entry.last_used_frame = frame_;
    std::memcpy(entry.fetch, fetch, sizeof(entry.fetch));
    if (!Upload(device, cmd, fetch, entry)) {
      Release(device, entry);
      return nullptr;
    }
  }
  return entry.view;
}

void UiTextureCache::CheckAhead() {
  std::vector<Entry*> entries;
  for (auto& [key, entry] : entries_) {
    const bool used_before = entry.last_used_frame + 1 == frame_;
    if (used_before && entry.texture && entry.checked_frame != frame_) entries.push_back(&entry);
  }
  ParallelFor(entries.size(), 8, [&](size_t first, size_t last) {
    for (size_t i = first; i < last; ++i) Check(*entries[i]);
  });
}

void UiTextureCache::Check(Entry& entry) const {
  entry.checked_frame = frame_;
  entry.same = false;
  xenos::TextureInfo info;
  if (!xenos::TextureInfo::FromFetchConstant(ToFetch(entry.fetch), &info)) return;
  if (!small_changes_) {
    // Reading all of every texture took 2 ms a frame when done twice a second.
    constexpr uint32_t kSettledFrames = 30, kFramesApart = 64;
    const uint64_t sample_hash = HashGuestMemorySample(info);
    const bool same_sample = entry.texture && sample_hash == entry.sample_hash;
    entry.sample_hash = sample_hash;
    entry.unchanged_frames = same_sample ? entry.unchanged_frames + 1 : 0;
    // Not all in the same frame: the address decides which.
    const uint64_t turn = frame_ + (info.memory.base_address >> 12);
    if (entry.unchanged_frames > kSettledFrames && turn % kFramesApart != 0) {
      entry.same = true;
      return;
    }
  }
  entry.found_hash = HashGuestMemory(info);
  entry.same = entry.texture && entry.found_hash == entry.content_hash;
}

void UiTextureCache::FinishUploads() {
  if (conversions_.empty()) return;
  const WorkTimer timer(Work::kTextures);
  ParallelFor(conversions_.size(), 1, [&](size_t i, size_t) { conversions_[i](); });
  conversions_.clear();
}

bool UiTextureCache::Upload(nrhi::Device& device, nrhi::Cmd& cmd, const uint32_t fetch[6],
                            Entry& entry) {
  xenos::TextureInfo info;
  const xenos::TextureFetch f = ToFetch(fetch);
  if (!xenos::TextureInfo::FromFetchConstant(f, &info)) return false;
  // A new one has nothing to compare with: its hash is made with the conversion.
  const bool is_new = !entry.texture;
  if (!is_new && entry.checked_frame != frame_) Check(entry);
  if (!is_new && entry.same) return true;
  const WorkTimer timer(Work::kTextures);

  if (info.format == xenos::TextureFormat::k_DXT4_5 &&
      MayBeLogoTexture(info.width_minus_1 + 1, info.height_minus_1 + 1)) {
    if (is_new) Check(entry);
    std::vector<uint8_t> rgba;
    const LogoTexture logo = RedrawLogo(info, entry.found_hash, rgba);
    if (logo == LogoTexture::kNotYet) return false;
    // The redrawn one has another format than what the game's would.
    if (logo == LogoTexture::kRedrawn) return UploadRgba(device, cmd, info, rgba, entry);
    if (entry.redrawn) Release(device, entry);
    return UploadGuest(device, cmd, f, info, entry.texture == nullptr, entry);
  }
  return UploadGuest(device, cmd, f, info, is_new, entry);
}

LogoTexture UiTextureCache::RedrawLogo(const xenos::TextureInfo& info, uint64_t hash,
                                       std::vector<uint8_t>& rgba) const {
  GuestLevel level{};
  level.address = info.GetMipLocation(0, &level.offset_x, &level.offset_y, true);
  level.pitch = info.GetMipExtent(0, true).block_pitch_h;
  level.blocks_x = (info.width_minus_1 + 4) / 4;
  level.blocks_y = (info.height_minus_1 + 4) / 4;
  SwappedRange base;
  base.Load(info.memory.base_address, BaseLevelBytes(info), info.endianness);
  const uint32_t row_pitch = level.blocks_x * 16;
  std::vector<uint8_t> blocks(size_t(row_pitch) * level.blocks_y);
  CopyLevel(base, level, info.is_tiled, 16, blocks.data(), row_pitch);
  return RedrawLogoTexture(hash, info.width_minus_1 + 1, info.height_minus_1 + 1, blocks.data(),
                           row_pitch, rgba);
}

bool UiTextureCache::UploadRgba(nrhi::Device& device, nrhi::Cmd& cmd,
                                const xenos::TextureInfo& info, const std::vector<uint8_t>& rgba,
                                Entry& entry) {
  Release(device, entry);
  const uint32_t width = info.width_minus_1 + 1, height = info.height_minus_1 + 1;
  const uint32_t row_pitch =
      (width * 4 + nrhi::kRowPitchAlignment - 1) & ~(nrhi::kRowPitchAlignment - 1);
  const UploadPool::Piece staging = staging_.TakePiece(device, size_t(row_pitch) * height);
  if (!staging.buffer) return false;
  for (uint32_t y = 0; y < height; ++y) {
    std::memcpy(staging.data + size_t(y) * row_pitch, &rgba[size_t(y) * width * 4], width * 4);
  }
  nrhi::TextureDesc desc;
  desc.kind = nrhi::TextureKind::k2D;
  desc.width = width;
  desc.height = height;
  desc.format = nrhi::Format::kR8G8B8A8_UNORM;
  desc.initial_state = nrhi::ResourceState::kCopyDest;
  entry.texture = device.CreateTexture(desc);
  if (!entry.texture) return false;
  nrhi::TextureViewDesc view_desc;
  view_desc.dimension = nrhi::ViewDimension::k2D;
  entry.view = device.CreateTextureView(entry.texture, view_desc);
  cmd.FlushBarriers();
  cmd.CopyBufferToTexture(entry.texture, 0, 0, staging.buffer, staging.offset, row_pitch, width,
                          height, 1);
  cmd.Barrier(entry.texture, nrhi::ResourceState::kCopyDest,
              nrhi::ResourceState::kPixelShaderResource);
  entry.content_hash = entry.found_hash;
  entry.redrawn = true;
  return entry.view != nullptr;
}

bool UiTextureCache::UploadGuest(nrhi::Device& device, nrhi::Cmd& cmd,
                                 const xenos::TextureFetch& f, const xenos::TextureInfo& info,
                                 bool is_new, Entry& entry) {
  const xenos::FormatInfo* format_info = info.GetFormatInfo();
  const nrhi::Format format = NativeFormat(info.format);
  const uint32_t block_w = format_info->block_width;
  const uint32_t block_h = format_info->block_height;
  const uint32_t bytes_per_block = format_info->GetBytesPerBlock();
  const uint32_t width = info.width_minus_1 + 1;
  const uint32_t height = info.height_minus_1 + 1;
  // Cube maps: 6 faces, each a 2D slice of the padded extent, 4 KB aligned;
  // only their base level is loaded so far.
  const bool is_cube = info.dimension == xenos::DataDimension::kCube;
  const uint32_t faces = is_cube ? 6 : 1;
  // 3D textures: every slice of the base level (no mips yet).
  const bool is_volume = info.dimension == xenos::DataDimension::k3D;
  const uint32_t depth = is_volume ? info.depth_or_array_size_minus_1 + 1 : 1;
  const uint32_t face_stride =
      (info.extent.block_pitch_h * info.extent.block_pitch_v * bytes_per_block +
       xenos::kTextureSubresourceAlignmentBytes - 1) &
      ~(xenos::kTextureSubresourceAlignmentBytes - 1);
  // The mip chain, unless the texture has none or the sampler uses only the
  // base level. Levels the game sets up but doesn't use (below
  // mip_min_level) are still loaded; the sampler's range isn't applied yet.
  uint32_t levels = 1;
  if (!is_cube && !is_volume && info.memory.mip_address &&
      f.mip_filter != xenos::TextureFilter::kBaseMap) {
    levels = std::min(info.mip_max_level + 1, info.GetMaxMipLevels());
  }

  // Each level: guest location, staging placement (512-byte aligned, as
  // D3D12 copy sources require) and row pitch.
  constexpr size_t kPlacementAlignment = 512;
  struct Level {
    GuestLevel guest;
    uint32_t row_pitch;
    size_t staging_offset;
  };
  std::vector<Level> plan;
  size_t staging_size = 0;
  // The packed tail tile lies past the mip size the texture info reports,
  // so the mip range loaded is extended to cover every level read.
  uint32_t mip_end = info.memory.mip_address + info.memory.mip_size;
  for (uint32_t face = 0; face < faces; ++face) {
    for (uint32_t mip = 0; mip < levels; ++mip) {
      Level level{};
      const uint32_t address = info.GetMipLocation(mip, &level.guest.offset_x,
                                                   &level.guest.offset_y, true);
      // A packed level's place in its tile comes from the emulator's
      // routine: GetMipLocation's offsets are only right for square
      // textures (the smallest levels of a 1024x512 read past their data).
      uint32_t offset_z;
      if (info.has_packed_mips) {
        xenos::GetPackedMipOffset(width, height, 1, info.format, mip, level.guest.offset_x,
                                  level.guest.offset_y, offset_z);
      }
      level.guest.address = address + face * face_stride;
      const xenos::TextureExtent extent = info.GetMipExtent(mip, true);
      level.guest.pitch = extent.block_pitch_h;
      if (mip > 0) {
        mip_end = std::max(mip_end, address + extent.GetAllBlocks() * bytes_per_block);
      }
      level.guest.blocks_x = (std::max(1u, width >> mip) + block_w - 1) / block_w;
      level.guest.blocks_y = (std::max(1u, height >> mip) + block_h - 1) / block_h;
      level.guest.depth = depth;
      level.guest.pitch_v = extent.block_pitch_v;
      level.row_pitch = (level.guest.blocks_x * bytes_per_block + nrhi::kRowPitchAlignment - 1) &
                        ~(nrhi::kRowPitchAlignment - 1);
      level.staging_offset = staging_size;
      staging_size += (size_t(level.row_pitch) * level.guest.blocks_y * depth +
                       kPlacementAlignment - 1) &
                      ~(kPlacementAlignment - 1);
      plan.push_back(level);
    }
  }

  const UploadPool::Piece staging = staging_.TakePiece(device, staging_size);
  if (!staging.buffer) return false;
  uint8_t* const mapped = staging.data;
  conversions_.push_back([=, this, &entry] {
    if (is_new) Check(entry);
    entry.content_hash = entry.found_hash;
    thread_local SwappedRange base, mips;
    base.Load(info.memory.base_address, BaseLevelBytes(info), info.endianness);
    if (levels > 1) {
      mips.Load(info.memory.mip_address, mip_end - info.memory.mip_address, info.endianness);
    }
    for (size_t i = 0; i < plan.size(); ++i) {
      const bool is_base = i % levels == 0;
      CopyLevel(is_base ? base : mips, plan[i].guest, info.is_tiled, bytes_per_block,
                mapped + plan[i].staging_offset, plan[i].row_pitch);
    }
  });
  // Block-aligned, as BC formats require.
  const uint32_t texture_width = plan[0].guest.blocks_x * block_w;
  const uint32_t texture_height = plan[0].guest.blocks_y * block_h;
  if (entry.texture) {
    cmd.Barrier(entry.texture, nrhi::ResourceState::kPixelShaderResource,
                nrhi::ResourceState::kCopyDest);
  } else {
    const WorkTimer timer(Work::kTextureCreation);
    nrhi::TextureDesc desc;
    desc.kind = is_cube ? nrhi::TextureKind::kCube
                : is_volume ? nrhi::TextureKind::k3D
                            : nrhi::TextureKind::k2D;
    desc.depth = depth;
    desc.width = texture_width;
    desc.height = texture_height;
    desc.mip_levels = levels;
    desc.format = format;
    desc.initial_state = nrhi::ResourceState::kCopyDest;
    entry.texture = device.CreateTexture(desc);
    if (!entry.texture) return false;
    nrhi::TextureViewDesc view_desc;
    view_desc.dimension = is_cube     ? nrhi::ViewDimension::kCube
                          : is_volume ? nrhi::ViewDimension::k3D
                                      : nrhi::ViewDimension::k2D;
    for (int i = 0; i < 4; ++i) {
      view_desc.swizzle[i] = NativeSwizzle((f.swizzle >> (i * 3)) & 7, f.format);
    }
    entry.view = device.CreateTextureView(entry.texture, view_desc);
  }
  cmd.FlushBarriers();
  for (size_t i = 0; i < plan.size(); ++i) {
    const uint32_t face = uint32_t(i / levels), mip = uint32_t(i % levels);
    cmd.CopyBufferToTexture(entry.texture, mip, face, staging.buffer,
                            staging.offset + plan[i].staging_offset,
                            plan[i].row_pitch, plan[i].guest.blocks_x * block_w,
                            plan[i].guest.blocks_y * block_h, depth);
  }
  cmd.Barrier(entry.texture, nrhi::ResourceState::kCopyDest,
              nrhi::ResourceState::kPixelShaderResource);
  return entry.view != nullptr;
}

void UiTextureCache::EndFrame(nrhi::Device& device) {
  for (auto it = entries_.begin(); it != entries_.end();) {
    if (frame_ - it->second.last_used_frame > kEvictAfterFrames) {
      Release(device, it->second);
      it = entries_.erase(it);
    } else {
      ++it;
    }
  }
  ++frame_;
}

void UiTextureCache::Clear(nrhi::Device& device) {
  for (auto& [key, entry] : entries_) Release(device, entry);
  entries_.clear();
}

void UiTextureCache::Release(nrhi::Device& device, Entry& entry) {
  ReleaseLater(entry.view);
  ReleaseLater(entry.texture);
  entry.view = nullptr;
  entry.texture = nullptr;
  entry.content_hash = 0;
  entry.sample_hash = 0;
  entry.unchanged_frames = 0;
  entry.redrawn = false;
}

}  // namespace moto::native

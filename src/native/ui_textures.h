// Native renderer: guest texture cache for the 2D pass.
//
// Turns an Xbox 360 texture (fetch constant + guest memory) into a native
// texture: untiles it, swaps its bytes to little-endian and uploads the base
// level once. Each frame a used texture's guest memory is re-hashed, so
// textures the game rewrites (Scaleform's glyph cache) are re-uploaded.

#pragma once

#include <cstdint>
#include <functional>
#include <unordered_map>
#include <vector>

#include <rex/gpu/native_rhi.h>
#include <rex/xenos/format.h>
#include <rex/xenos/texture.h>

#include "native/title_logo.h"
#include "native/upload_pool.h"

namespace moto::native {

// Whether the cache can load this texture (2D, cube or 3D, in a format it
// converts).
bool IsUiTextureSupported(const uint32_t fetch[6]);

// View swizzle for one channel of a Xenos fetch swizzle (0-3 RGBA, 4 zero,
// 5 one), with missing channels repeating the format's last stored one.
rex::gpu::nrhi::Swizzle NativeSwizzle(uint32_t xbox, rex::xenos::TextureFormat format);

// Whether the fetch constant describes a cube map (6 faces).
bool IsCubeTexture(const uint32_t fetch[6]);

// Whether the fetch constant describes a 3D (volume) texture.
bool IsVolumeTexture(const uint32_t fetch[6]);

class UiTextureCache {
 public:
  // Whether every frame looks at all of each texture for changes. Text needs that: a new
  // letter is a small change. Otherwise, textures that stay the same are only sampled,
  // and looked at in full now and then.
  explicit UiTextureCache(bool small_changes) : small_changes_(small_changes) {}

  // Returns a view of the texture, uploading it if new or changed, or nullptr.
  // FinishUploads has to follow before the GPU gets these commands.
  rex::gpu::nrhi::TextureView* Get(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd,
                                   const uint32_t fetch[6]);

  // Optional, before a frame's many Gets: checks the textures of the frame before for
  // changes, on several cores. The others are checked by Get. GPU thread only.
  void CheckAhead();

  // Converts the textures that Get found new or changed, on several cores. GPU thread only.
  void FinishUploads();

  // Call once per frame: frees textures unused for a while.
  void EndFrame(rex::gpu::nrhi::Device& device);

  void Clear(rex::gpu::nrhi::Device& device);

 private:
  struct Entry {
    rex::gpu::nrhi::Texture* texture = nullptr;
    rex::gpu::nrhi::TextureView* view = nullptr;
    uint32_t fetch[6] = {};
    uint64_t content_hash = 0;  // of what the texture holds
    uint64_t found_hash = 0;    // of guest memory, when last read in full
    uint64_t sample_hash = 0;
    uint32_t unchanged_frames = 0;
    uint64_t last_used_frame = 0;
    uint64_t checked_frame = 0;  // when Check last ran
    bool same = false;           // what it found: nothing to upload
    bool redrawn = false;        // holds the port's own version (title_logo.h)
  };

  // Compares guest memory with what the entry's texture holds. Any thread, one per entry.
  void Check(Entry& entry) const;

  bool Upload(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd, const uint32_t fetch[6],
              Entry& entry);
  // The parts of Upload: the game's texture as it is, or one of the logo's redrawn.
  bool UploadGuest(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd,
                   const rex::xenos::TextureFetch& f, const rex::xenos::TextureInfo& info,
                   bool is_new, Entry& entry);
  LogoTexture RedrawLogo(const rex::xenos::TextureInfo& info, uint64_t hash,
                         std::vector<uint8_t>& rgba) const;
  bool UploadRgba(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd,
                  const rex::xenos::TextureInfo& info, const std::vector<uint8_t>& rgba,
                  Entry& entry);
  static void Release(rex::gpu::nrhi::Device& device, Entry& entry);

  const bool small_changes_;
  std::unordered_map<uint64_t, Entry> entries_;
  std::vector<std::function<void()>> conversions_;  // for FinishUploads
  UploadPool staging_{rex::gpu::nrhi::BufferBindClass::kCopySrc};
  uint64_t frame_ = 1;
};

}  // namespace moto::native

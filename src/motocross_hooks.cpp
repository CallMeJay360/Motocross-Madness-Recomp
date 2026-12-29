// motocross - ReXGlue Recompiled Project
//
// Avatar support. The game's built-in XAVATAR library calls the XamAvatar*
// exports, which the SDK only stubs ("Missing Avatar Pack"). These hooks answer
// them with real avatars built from the console's AvatarAssetPack.toc by
// src/avatar/xam_avatar_assets.cpp (Kixenia/Xenia, BSD, see LICENSE.kixenia),
// and implement the kernel's LDI* LZX decompression the library also uses.
//
// Files (folder "avatar" next to the working directory or the game files):
//   avatar/pack/AvatarAssetPack.toc   from system update FFFE07DF00000002
//   avatar/manifest.bin               optional: your own profile's avatar
//   avatar/defaults/Avatar6400.Avatar stock avatar used when no manifest.bin

#include "generated/default/motocross_funcs.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <rex/platform/perf.h>
#include <rex/kernel/thread_registry.h>
#include <rex/kernel/title_paths.h>
#include <rex/kernel/title_runtime.h>
#include <rex/logging/log_category.h>
#include <rex/module.h>
#include <rex/ppc/hook.h>

#include "aspect_ratio.h"
#include "avatar/lzx_frame.h"
#include "avatar/xam_avatar_assets.h"
#include "avatar/xe_compat.h"
#include "game_frame.h"
#include "native/native.h"
#include "player_avatar.h"
#include "profiles.h"

namespace avatar = xe::kernel::xam::avatar;
namespace rk = rex::kernel;
using rex::u32;

// ---------------------------------------------------------------------------
// Where the avatar files live
// ---------------------------------------------------------------------------
namespace {

std::vector<std::filesystem::path> AvatarDirs() {
  std::vector<std::filesystem::path> dirs;
  dirs.emplace_back(std::filesystem::current_path() / "avatar");
  if (auto* runtime = REX_RUNTIME()) {
    const auto root = runtime->GetTitlePaths().game_root.Get();
    if (!root.empty()) dirs.emplace_back(std::filesystem::absolute(root).parent_path() / "avatar");
  }
  return dirs;
}

// "Your Avatar" next to the launcher, where players put their own. Empty if there is none.
std::filesystem::path PlayersAvatarFolder() {
  auto* runtime = REX_RUNTIME();
  if (!runtime || runtime->GetTitlePaths().game_root.Get().empty()) return {};
  // game_root is <folder>/data/assets.
  const auto root = std::filesystem::absolute(runtime->GetTitlePaths().game_root.Get());
  const auto folder = root.parent_path().parent_path() / "Your Avatar";
  std::error_code ec;
  return std::filesystem::is_directory(folder, ec) ? folder : std::filesystem::path();
}

std::filesystem::path FindAvatarFile(const std::filesystem::path& relative) {
  const auto dirs = AvatarDirs();
  for (const auto& dir : dirs) {
    std::error_code ec;
    if (std::filesystem::exists(dir / relative, ec)) return dir / relative;
  }
  return dirs.front() / relative;
}

}  // namespace

namespace dcc {
std::filesystem::path AvatarPackPath() {
  auto path = FindAvatarFile("pack/AvatarAssetPack.toc");
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) path = FindAvatarFile("AvatarAssetPack.toc");
  return path;
}
}  // namespace dcc

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
namespace {

uint8_t* Guest(u32 address) { return address ? xe::GuestPointer(address) : nullptr; }

// Completes the title's XOVERLAPPED when it passed one, like XAM does.
u32 Finish(u32 overlapped, X_HRESULT hr) {
  if (!overlapped) return hr;
  auto* dispatcher = rex::AppInterfaces::Get<rk::IOverlappedDispatcher>();
  if (!dispatcher) return hr;
  rk::CompletionOptions options{
      .result = XSUCCEEDED(hr) ? 0u : 0x0000065Bu /*ERROR_FUNCTION_FAILED*/,
      .extended_error = hr,
      .length = 0u,
  };
  dispatcher->Complete(overlapped, options);
  return 0x3E5;  // ERROR_IO_PENDING
}

// One avatar per local player for the whole session. Player 1's is the playing rider's
// (profiles.h): Rider 1 gets "Your Avatar/avatar.bin", their saved one, manifest.bin or the
// stock avatar; other riders their saved one. Without any it is random, and saved so the rider
// stays the same from then on. Rider 1's is also copied to "Your Avatar", for the player to
// see and replace. Other players get random ones.
std::mutex manifest_mutex;
std::map<u32, std::array<uint8_t, avatar::kManifestSize>> manifests;

bool ReadManifestFile(const std::filesystem::path& path, uint8_t* out) {
  std::ifstream in(path, std::ios::binary);
  std::array<char, avatar::kManifestSize + 1> buf{};
  in.read(buf.data(), buf.size());
  if (in.gcount() != static_cast<std::streamsize>(avatar::kManifestSize)) return false;
  std::memcpy(out, buf.data(), avatar::kManifestSize);
  return true;
}

void WriteManifestFile(const std::filesystem::path& path, const uint8_t* manifest) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream(path, std::ios::binary)
      .write(reinterpret_cast<const char*>(manifest), avatar::kManifestSize);
}

bool LoadManifest(u32 user_index, uint8_t* out) {
  std::lock_guard lock(manifest_mutex);
  auto found = manifests.find(user_index);
  if (found == manifests.end()) {
    std::array<uint8_t, avatar::kManifestSize> manifest{};
    bool ok = false;
    const bool first_rider = moto::profiles::Active() <= 1;
    const auto players_folder = PlayersAvatarFolder();
    const auto players_file =
        !first_rider || players_folder.empty() ? std::filesystem::path()
                                               : players_folder / "avatar.bin";
    const auto rider_file = moto::profiles::AvatarFile();
    if (user_index == 0) {
      std::vector<std::filesystem::path> paths;
      if (!players_file.empty()) paths.push_back(players_file);
      paths.push_back(rider_file);
      if (first_rider) {
        paths.push_back(FindAvatarFile("manifest.bin"));
        paths.push_back(FindAvatarFile("defaults/Avatar6400.Avatar"));
      }
      for (const auto& path : paths) {
        if (ReadManifestFile(path, manifest.data())) {
          REXLOG_INFO("Avatar: player 1 avatar from '{}'", path.string());
          ok = true;
          break;
        }
      }
    }
    if (!ok && !avatar::RandomManifests(manifest.data(), 1, 3)) {
      REXLOG_ERROR("Avatar: no avatar available (is AvatarAssetPack.toc in place?)");
      return false;
    }
    if (!ok && user_index == 0) {
      WriteManifestFile(first_rider ? AvatarDirs().back() / "manifest.bin" : rider_file,
                        manifest.data());
    }
    std::error_code exists_error;
    if (user_index == 0 && !players_file.empty() &&
        !std::filesystem::exists(players_file, exists_error)) {
      WriteManifestFile(players_file, manifest.data());
    }
    found = manifests.emplace(user_index, manifest).first;
  }
  std::memcpy(out, found->second.data(), avatar::kManifestSize);
  return true;
}

}  // namespace

bool moto::PlayerAvatar(AvatarManifest& manifest) { return LoadManifest(0, manifest.data()); }

void moto::PreviewPlayerAvatar(const AvatarManifest& manifest) {
  std::lock_guard lock(manifest_mutex);
  manifests[0] = manifest;
}

void moto::SavePlayerAvatar(const AvatarManifest& manifest) {
  PreviewPlayerAvatar(manifest);
  std::lock_guard lock(manifest_mutex);
  const auto folder = PlayersAvatarFolder();
  const bool first_rider = moto::profiles::Active() <= 1;
  WriteManifestFile(first_rider && !folder.empty() ? folder / "avatar.bin"
                                                   : moto::profiles::AvatarFile(),
                    manifest.data());
}

// ---------------------------------------------------------------------------
// Aspect ratio fix.
//
// Every game camera is created with the 16:9 shape (constant at 0x820090F8,
// stored at camera+284) and a vertical field of view (camera+272). The camera
// builds its projection with sub_8232C8E0(matrix r3, fov_y f1 in radians,
// aspect f2, near f3, far f4). The game's 16:9 view is treated as the minimum
// view, never cropped:
//   wider than 16:9  -> same vertical FOV, wider aspect (more at the sides)
//   taller than 16:9 -> same horizontal FOV, taller view (more at top/bottom)
// Only 16:9 cameras are changed, so shadow and other special cameras keep
// their own shapes. The emulated image stays 1280x720 and is stretched to the
// screen's shape, which this exactly compensates; the native renderer draws at
// that shape.
//
// The camera's stored shape (camera+284) is set too, so every system that reads
// it (e.g. the CAMERA_FOV_HORIZONTAL shader value) agrees with the wide view.
//
// The game's view manager (sub_823D9450) sets every view's shape again each
// frame, so a changed aspect ratio (aspect_ratio.h) shows at once.
// ---------------------------------------------------------------------------
namespace {
using moto::kGameAspect;
constexpr u32 kCameraAspectOffset = 284;

bool IsNear(double a, double b) { return std::abs(a - b) < 0.005; }

// Equal when no camera is being rebuilt.
std::atomic<u32> g_camera_rebuilds_started = 0, g_camera_rebuilds_finished = 0;
}  // namespace

// Camera constructor: every camera starts with the 16:9 shape.
REX_HOOK_RAW(sub_823D0438) {
  const u32 camera = static_cast<u32>(ctx.r3.u64);
  __imp__sub_823D0438(ctx, base);
  xe::store_and_swap<float>(xe::GuestPointer(camera + kCameraAspectOffset),
                            static_cast<float>(moto::CurrentScreenFrame().Aspect()));
}

// Camera::SetAspect(f1): stores the shape, then rebuilds the projection.
REX_HOOK_RAW(sub_823D01C8) {
  if (IsNear(ctx.f1.f64, kGameAspect)) ctx.f1.f64 = moto::CurrentScreenFrame().Aspect();
  ++g_camera_rebuilds_started;
  __imp__sub_823D01C8(ctx, base);
  ++g_camera_rebuilds_finished;
}

// Is a box in the camera's view? (r3 camera, r4 box; returns 0 for no)
//
// While a camera is being rebuilt it is marked as not ready, and this answers
// "no" for everything. The particle thread runs alongside the rebuild and hit
// that moment about once a second, so sand clouds vanished for one frame and
// the main menu's sandstorm flashed. The test now waits for the rebuild (about
// a microsecond), and starts over if one began while it ran.
REX_HOOK_RAW(sub_823CE6E8) {
  const auto camera = ctx.r3, box = ctx.r4;
  for (;;) {
    const u32 finished = g_camera_rebuilds_finished;
    const u32 started = g_camera_rebuilds_started;
    if (started != finished) {
      std::this_thread::yield();
      continue;
    }
    ctx.r3 = camera;
    ctx.r4 = box;
    __imp__sub_823CE6E8(ctx, base);
    if (g_camera_rebuilds_started == started) return;
  }
}

// Projection build: fov_y f1 (radians), aspect f2. Only called by the above.
REX_HOOK_RAW(sub_8232C8E0) {
  const double aspect = moto::CurrentScreenFrame().Aspect();
  if (aspect < kGameAspect && IsNear(ctx.f2.f64, aspect)) {
    // Keep the 16:9 horizontal view: tan(fov_y/2) grows by 16:9 / aspect.
    ctx.f1.f64 = 2.0 * std::atan(std::tan(ctx.f1.f64 * 0.5) * kGameAspect / aspect);
  }
  __imp__sub_8232C8E0(ctx, base);
}

// HUD shape.
//
// The HUD and menus are Scaleform (Flash) movies. Scaleform's BeginDisplay
// sets the D3D viewport (sub_8296FCE8, r4 = D3DVIEWPORT9 {X, Y, Width,
// Height, ...}) from return address 0x82469070. The game's 1280x720 frame
// covers the whole screen whatever its shape, so that viewport is shrunk to a
// centered 16:9 box and the HUD keeps its shape.
//
// Known limit: this also centers the menus and the title screen. Telling the
// in-game HUD apart (movies are drawn by sub_824BDE98, r3 = movie) is parked;
// searching the movie object for its .swf name found nothing and was too slow.
// ---------------------------------------------------------------------------
namespace {
constexpr u32 kScaleformViewportCaller = 0x82469070;
}  // namespace

// D3D SetViewport: shrink the in-game HUD's full-screen viewport.
REX_HOOK_RAW(sub_8296FCE8) {
  const u32 vp = ctx.r4.u32;
  const double aspect = moto::CurrentScreenFrame().Aspect();
  if (IsNear(aspect, kGameAspect) || !vp ||
      static_cast<u32>(ctx.lr) != kScaleformViewportCaller) {
    __imp__sub_8296FCE8(ctx, base);
    return;
  }
  u32 original[4];
  for (int i = 0; i < 4; ++i) original[i] = xe::load_and_swap<u32>(xe::GuestPointer(vp + i * 4));
  u32 box[4] = {original[0], original[1], original[2], original[3]};
  if (aspect > kGameAspect) {
    box[2] = static_cast<u32>(original[2] * kGameAspect / aspect + 0.5);
    box[0] = original[0] + (original[2] - box[2]) / 2;
  } else {
    box[3] = static_cast<u32>(original[3] * aspect / kGameAspect + 0.5);
    box[1] = original[1] + (original[3] - box[3]) / 2;
  }
  for (int i = 0; i < 4; ++i) xe::store_and_swap<u32>(xe::GuestPointer(vp + i * 4), box[i]);
  __imp__sub_8296FCE8(ctx, base);
  for (int i = 0; i < 4; ++i) xe::store_and_swap<u32>(xe::GuestPointer(vp + i * 4), original[i]);
}

// sub_8297EE60 is the game's D3D swap, the only caller of VdSwap, so it runs once per
// presented frame.
REX_HOOK_RAW(sub_8297EE60) {
  moto::native::OnGuestFrameEnd();
  __imp__sub_8297EE60(ctx, base);
}

// ---------------------------------------------------------------------------
// XamAvatar*
// ---------------------------------------------------------------------------
namespace {

u32 XamAvatarInitialize(u32 version, u32 coordinate_mode, u32, u32, u32, u32) {
  avatar::SetInitializeParameters(version, coordinate_mode);
  return 0;
}

void XamAvatarShutdown() {}

u32 XamAvatarGetManifestLocalUser(u32 user_index, u32 manifest_ptr, u32 overlapped) {
  X_HRESULT hr = X_E_SUCCESS;
  if (user_index >= 4 || !manifest_ptr) {
    hr = X_E_INVALIDARG;
  } else if (!LoadManifest(user_index, Guest(manifest_ptr))) {
    hr = X_E_FAIL;
  }
  return Finish(overlapped, hr);
}

u32 XamAvatarGetMetadataRandom(u32 body_type, u32 count, u32 out_ptr, u32 overlapped) {
  X_HRESULT hr = X_E_INVALIDARG;
  if (!(body_type & ~3u) && count && count <= 100 && out_ptr) {
    hr = avatar::RandomManifests(Guest(out_ptr), count, body_type ? body_type : 3) ? X_E_SUCCESS
                                                                                  : X_E_FAIL;
  }
  return Finish(overlapped, hr);
}

u32 XamAvatarManifestGetBodyType(u32 manifest_ptr) {
  auto* manifest = Guest(manifest_ptr);
  return manifest ? avatar::ManifestBodyType(manifest) : 0;
}

u32 XamAvatarGetAssetsResultSize(u32 component_mask, u32 result_size_ptr, u32 gpu_size_ptr) {
  uint32_t result_size = 0, gpu_size = 0;
  avatar::GetAssetsResultSize(static_cast<uint16_t>(component_mask), &result_size, &gpu_size);
  if (auto* p = Guest(result_size_ptr)) xe::store_and_swap<uint32_t>(p, result_size);
  if (auto* p = Guest(gpu_size_ptr)) xe::store_and_swap<uint32_t>(p, gpu_size);
  return 0;
}

u32 XamAvatarGetAssets(u32 manifest_ptr, u32 component_mask, u32 flags, u32 result_buffer,
                       u32 gpu_buffer, u32 overlapped) {
  std::array<uint8_t, avatar::kManifestSize> manifest{};
  X_HRESULT hr = X_E_INVALIDARG;
  if (auto* src = Guest(manifest_ptr)) {
    std::memcpy(manifest.data(), src, manifest.size());  // XAM works on a copy
    hr = avatar::GetAssets(manifest.data(), static_cast<uint16_t>(component_mask), flags,
                           result_buffer, gpu_buffer);
  }
  return Finish(overlapped, hr);
}

u32 XamAvatarLoadAnimation(u32 asset_id_ptr, u32 /*flags*/, u32 output, u32 overlapped) {
  X_HRESULT hr = X_E_INVALIDARG;
  if (auto* id = Guest(asset_id_ptr); id && output) {
    hr = avatar::LoadAnimation(id, output);
  }
  return Finish(overlapped, hr);
}

u32 XamAvatarSetCustomAsset(u32 buffer_size, u32 asset_data_ptr, u32 color_count, u32 colors_ptr,
                            u32 slot_enabled, u32 manifest_ptr) {
  const X_HRESULT hr = avatar::SetCustomAsset(buffer_size, asset_data_ptr, color_count, colors_ptr,
                                              slot_enabled, manifest_ptr);
  return hr;
}

// Mip maps for the avatar textures are optional; the base level is enough.
u32 XamAvatarGenerateMipMaps(u32, u32, u32, u32) { return 0; }

// ---------------------------------------------------------------------------
// LDI*: the kernel's frame-by-frame LZX decompression (contexts kept on host)
// ---------------------------------------------------------------------------
constexpr u32 kLdiOk = 0, kLdiNoMemory = 1, kLdiBadParameters = 2, kLdiOverflow = 3,
              kLdiFailed = 4, kLdiConfiguration = 5;
constexpr u32 kLdiFrameSize = 0x8000;
constexpr u32 kLdiSourceBufferMin = kLdiFrameSize + 0x1800;

std::mutex ldi_mutex;
std::map<u32, std::unique_ptr<LzxFrameDecoder>> ldi_contexts;
u32 ldi_next_handle = 0x4C440001;

LzxFrameDecoder* LookupLdi(u32 handle) {
  auto it = ldi_contexts.find(handle);
  return it == ldi_contexts.end() ? nullptr : it->second.get();
}

u32 LDICreateDecompression(u32, u32 configuration_ptr, u32, u32, u32, u32 source_buffer_min_ptr,
                           u32 handle_ptr) {
  auto* configuration = Guest(configuration_ptr);
  auto* handle_out = Guest(handle_ptr);
  if (!configuration || !handle_out) return kLdiBadParameters;
  const uint32_t window_size = xe::load_and_swap<uint32_t>(configuration);
  if (!xe::is_pow2(window_size) || window_size < 0x8000 || window_size > 0x200000) {
    return kLdiConfiguration;
  }
  auto decoder = std::make_unique<LzxFrameDecoder>(window_size);
  if (!decoder->Reset()) return kLdiNoMemory;
  std::lock_guard lock(ldi_mutex);
  const u32 handle = ldi_next_handle++;
  ldi_contexts.emplace(handle, std::move(decoder));
  xe::store_and_swap<uint32_t>(handle_out, handle);
  if (auto* p = Guest(source_buffer_min_ptr)) xe::store_and_swap<uint32_t>(p, kLdiSourceBufferMin);
  return kLdiOk;
}

u32 LDIDecompress(u32 handle, u32 source, u32 source_size, u32 dest, u32 dest_size_ptr) {
  auto* dest_size_p = Guest(dest_size_ptr);
  if (!source || !dest || !dest_size_p) return kLdiBadParameters;
  std::lock_guard lock(ldi_mutex);
  auto* decoder = LookupLdi(handle);
  if (!decoder) return kLdiBadParameters;
  const uint32_t frame_size = xe::load_and_swap<uint32_t>(dest_size_p);
  if (frame_size > kLdiFrameSize) return kLdiOverflow;
  if (source_size > kLdiSourceBufferMin) return kLdiBadParameters;
  if (frame_size && !decoder->Decompress(Guest(source), source_size, Guest(dest), frame_size)) {
    REXLOG_ERROR("LDIDecompress: frame of {:X} bytes at {:08X} did not inflate to {:X}",
                 source_size, source, frame_size);
    xe::store_and_swap<uint32_t>(dest_size_p, 0);
    return kLdiFailed;
  }
  xe::store_and_swap<uint32_t>(dest_size_p, frame_size);
  // The host wrote guest memory directly: tell the GPU caches it changed
  // (textures decompressed here would otherwise keep a stale copy).
  xe::GuestWritten(dest, frame_size);
  return kLdiOk;
}

u32 LDIResetDecompression(u32 handle) {
  std::lock_guard lock(ldi_mutex);
  auto* decoder = LookupLdi(handle);
  if (!decoder) return kLdiBadParameters;
  return decoder->Reset() ? kLdiOk : kLdiNoMemory;
}

u32 LDIDestroyDecompression(u32 handle) {
  std::lock_guard lock(ldi_mutex);
  return ldi_contexts.erase(handle) ? kLdiOk : kLdiBadParameters;
}

}  // namespace

REX_EXPORT(__imp__XamAvatarInitialize, XamAvatarInitialize)
REX_EXPORT(__imp__XamAvatarShutdown, XamAvatarShutdown)
REX_EXPORT(__imp__XamAvatarGetManifestLocalUser, XamAvatarGetManifestLocalUser)
REX_EXPORT(__imp__XamAvatarGetMetadataRandom, XamAvatarGetMetadataRandom)
REX_EXPORT(__imp__XamAvatarManifestGetBodyType, XamAvatarManifestGetBodyType)
REX_EXPORT(__imp__XamAvatarGetAssetsResultSize, XamAvatarGetAssetsResultSize)
REX_EXPORT(__imp__XamAvatarGetAssets, XamAvatarGetAssets)
REX_EXPORT(__imp__XamAvatarLoadAnimation, XamAvatarLoadAnimation)
REX_EXPORT(__imp__XamAvatarSetCustomAsset, XamAvatarSetCustomAsset)
REX_EXPORT(__imp__XamAvatarGenerateMipMaps, XamAvatarGenerateMipMaps)
REX_EXPORT(__imp__LDICreateDecompression, LDICreateDecompression)
REX_EXPORT(__imp__LDIDecompress, LDIDecompress)
REX_EXPORT(__imp__LDIResetDecompression, LDIResetDecompression)
REX_EXPORT(__imp__LDIDestroyDecompression, LDIDestroyDecompression)

// Native renderer: AMD FSR 3.1 upscaling. See fsr3_pass.h.

#include "native/fsr3_pass.h"

#include <algorithm>
#include <filesystem>

#include <rex/logging/log_category.h>

#ifdef _WIN32
#include <dx12/ffx_api_dx12.h>
#include <ffx_api_loader.h>
#include <ffx_upscale.h>
#endif

namespace moto::native {
namespace nrhi = rex::gpu::nrhi;

#ifdef _WIN32
namespace {

constexpr nrhi::Format kOutputFormat = nrhi::Format::kR10G10B10A2_UNORM;

// AMD's functions, all nullptr if the DLL isn't there.
const ffxFunctions& Ffx() {
  static const ffxFunctions functions = [] {
    ffxFunctions loaded = {};
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const auto dll = std::filesystem::path(exe).replace_filename(L"amd_fidelityfx_dx12.dll");
    if (const HMODULE module = LoadLibraryW(dll.c_str())) ffxLoadFunctions(&loaded, module);
    return loaded;
  }();
  return functions;
}

void LogMessage(uint32_t type, const wchar_t* message) {
  std::string text;
  for (; *message; ++message) text += *message < 128 ? char(*message) : '?';
  REXLOG_WARN("FSR 3 ({}): {}", type == FFX_API_MESSAGE_TYPE_ERROR ? "error" : "warning", text);
}

}  // namespace

bool Fsr3Pass::Init(nrhi::Device& device) {
  const ffxFunctions& ffx = Ffx();
  ready_ = device.backend() == nrhi::Backend::kD3D12 && ffx.CreateContext &&
           ffx.DestroyContext && ffx.Dispatch;
  return ready_;
}

void Fsr3Pass::DestroyOldContexts(nrhi::Device& device) {
  std::erase_if(old_contexts_, [&](OldContext& old) {
    if (old.submission > device.CompletedSubmission()) return false;
    Ffx().DestroyContext(&old.handle, nullptr);
    return true;
  });
}

bool Fsr3Pass::UpdateContext(nrhi::Device& device, const TemporalUpscaleInput& input) {
  if (context_.width == input.width && context_.height == input.height &&
      context_.output_width == input.output_width &&
      context_.output_height == input.output_height) {
    return !failed_;
  }
  if (context_.handle) old_contexts_.push_back({context_.handle, device.CurrentSubmission()});
  context_ = {nullptr, input.width, input.height, input.output_width, input.output_height};
  reset_ = true;

  ffxCreateBackendDX12Desc backend = {};
  backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
  backend.device = static_cast<ID3D12Device*>(device.NativeDevice());
  ffxCreateContextDescUpscale desc = {};
  desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
  desc.header.pNext = &backend.header;
  desc.flags = FFX_UPSCALE_ENABLE_DEPTH_INVERTED | FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE;
  desc.maxRenderSize = {input.width, input.height};
  desc.maxUpscaleSize = {input.output_width, input.output_height};
  desc.fpMessage = &LogMessage;
  const ffxReturnCode_t result = Ffx().CreateContext(&context_.handle, &desc.header, nullptr);
  failed_ = result != FFX_API_RETURN_OK;
  if (failed_) {
    context_.handle = nullptr;
    REXLOG_ERROR("FSR 3: no context for {}x{} to {}x{} (error {})", input.width, input.height,
                 input.output_width, input.output_height, result);
  } else {
    REXLOG_INFO("FSR 3: {}x{} to {}x{}", input.width, input.height, input.output_width,
                input.output_height);
  }
  return !failed_;
}

nrhi::TextureView* Fsr3Pass::Upscale(nrhi::Device& device, nrhi::Cmd& cmd,
                                     const TemporalUpscaleInput& input) {
  DestroyOldContexts(device);
  if (!ready_ || !UpdateContext(device, input) ||
      !output_.Resize(device, input.output_width, input.output_height, kOutputFormat,
                      nrhi::kTextureUsageUnorderedAccess)) {
    return nullptr;
  }
  const auto resource = [&](nrhi::TextureView* view, uint32_t state) {
    return ffxApiGetResourceDX12(static_cast<ID3D12Resource*>(device.NativeResource(view)), state);
  };
  constexpr uint32_t kReadable = FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ;
  const auto now = std::chrono::steady_clock::now();
  const float milliseconds = std::chrono::duration<float, std::milli>(now - last_time_).count();
  last_time_ = now;

  ffxDispatchDescUpscale desc = {};
  desc.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
  desc.color = resource(input.color, kReadable);
  desc.depth = resource(input.depth, kReadable);
  desc.motionVectors = resource(input.motion, kReadable);
  desc.output = resource(output_.view, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
  desc.jitterOffset = {input.shift.x, input.shift.y};
  desc.motionVectorScale = {float(input.width), float(input.height)};
  desc.renderSize = {input.width, input.height};
  desc.upscaleSize = {input.output_width, input.output_height};
  desc.frameTimeDelta = std::clamp(milliseconds, 1.0f, 100.0f);
  desc.preExposure = 1.0f;
  desc.reset = reset_;
  desc.cameraNear = input.world.far_plane;  // swapped, as AMD asks for reversed depth
  desc.cameraFar = input.world.near_plane;
  desc.cameraFovAngleVertical = input.world.vertical_view;
  desc.viewSpaceToMetersFactor = 1.0f;
  desc.flags = FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB;
  reset_ = false;

  cmd.Barrier(output_.texture, nrhi::ResourceState::kPixelShaderResource,
              nrhi::ResourceState::kUnorderedAccess);
  cmd.FlushBarriers();
  cmd.SetRenderTargets(nullptr, nullptr);
  cmd.RecordNative([desc, context = context_.handle](void* command_list) mutable {
    desc.commandList = command_list;
    const ffxReturnCode_t result = Ffx().Dispatch(&context, &desc.header);
    static bool logged = false;
    if (result != FFX_API_RETURN_OK && !logged) {
      logged = true;
      REXLOG_ERROR("FSR 3: drawing failed (error {})", result);
    }
  });
  cmd.Barrier(output_.texture, nrhi::ResourceState::kUnorderedAccess,
              nrhi::ResourceState::kPixelShaderResource);
  cmd.FlushBarriers();
  return output_.view;
}

#else

bool Fsr3Pass::Init(nrhi::Device&) { return false; }
nrhi::TextureView* Fsr3Pass::Upscale(nrhi::Device&, nrhi::Cmd&, const TemporalUpscaleInput&) {
  return nullptr;
}

#endif

}  // namespace moto::native

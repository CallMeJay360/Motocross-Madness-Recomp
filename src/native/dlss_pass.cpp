// Native renderer: NVIDIA DLSS upscaling. See dlss_pass.h.

#include "native/dlss_pass.h"

#include <algorithm>
#include <atomic>
#include <filesystem>

#include <rex/logging/log_category.h>

#ifdef _WIN32
#include <windows.h>

#include <d3d12.h>
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers_d3d.h>
#endif

namespace moto::native {
namespace nrhi = rex::gpu::nrhi;

#ifdef _WIN32
namespace {

constexpr nrhi::Format kOutputFormat = nrhi::Format::kR10G10B10A2_UNORM;
// NVIDIA tells projects apart by it; made up at random for this one.
constexpr const char* kProjectId = "f0b87fc4-dc12-4323-adbe-b5434a8e7572";

// NVIDIA's name for how much is enlarged; it picks the network.
NVSDK_NGX_PerfQuality_Value QualityFor(uint32_t width, uint32_t output_width) {
  const float ratio = float(output_width) / float(width);
  if (ratio <= 1.05f) return NVSDK_NGX_PerfQuality_Value_DLAA;  // sizes are rounded
  if (ratio <= 1.6f) return NVSDK_NGX_PerfQuality_Value_MaxQuality;
  if (ratio <= 1.8f) return NVSDK_NGX_PerfQuality_Value_Balanced;
  if (ratio <= 2.5f) return NVSDK_NGX_PerfQuality_Value_MaxPerf;
  return NVSDK_NGX_PerfQuality_Value_UltraPerformance;
}

}  // namespace

struct DlssPass::Feature {
  uint32_t width, height, output_width, output_height;
  NVSDK_NGX_Handle* handle = nullptr;
  NVSDK_NGX_Parameter* parameters = nullptr;
  bool created = false;
  std::atomic<bool> failed = false;

  bool IsFor(const TemporalUpscaleInput& input) const {
    return width == input.width && height == input.height &&
           output_width == input.output_width && output_height == input.output_height;
  }

  // It can only be made while recording commands, before its first use.
  void Create(ID3D12GraphicsCommandList* command_list) {
    created = true;
    NVSDK_NGX_DLSS_Create_Params desc = {};
    desc.Feature.InWidth = width;
    desc.Feature.InHeight = height;
    desc.Feature.InTargetWidth = output_width;
    desc.Feature.InTargetHeight = output_height;
    desc.Feature.InPerfQualityValue = QualityFor(width, output_width);
    desc.InFeatureCreateFlags =
        NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
    NVSDK_NGX_Result result = NVSDK_NGX_D3D12_AllocateParameters(&parameters);
    if (NVSDK_NGX_SUCCEED(result)) {
      // Give the video memory back when the size changes.
      NVSDK_NGX_Parameter_SetI(parameters, NVSDK_NGX_Parameter_FreeMemOnReleaseFeature, 1);
      result = NGX_D3D12_CREATE_DLSS_EXT(command_list, 1, 1, &handle, parameters, &desc);
    }
    failed = NVSDK_NGX_FAILED(result);
    if (failed) {
      REXLOG_ERROR("DLSS: can't do {}x{} to {}x{} (error {:08X})", width, height, output_width,
                   output_height, uint32_t(result));
    } else {
      REXLOG_INFO("DLSS: {}x{} to {}x{}", width, height, output_width, output_height);
    }
  }

  // Not a destructor: when the game closes, the graphics device goes before the renderer.
  void Release() {
    if (handle) NVSDK_NGX_D3D12_ReleaseFeature(handle);
    if (parameters) NVSDK_NGX_D3D12_DestroyParameters(parameters);
  }
};

bool DlssPass::Init(nrhi::Device& device) {
  if (device.backend() != nrhi::Backend::kD3D12) return false;
  wchar_t exe[MAX_PATH] = {};
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  const std::wstring folder = std::filesystem::path(exe).parent_path().wstring();
  if (!std::filesystem::exists(std::filesystem::path(folder) / L"nvngx_dlss.dll")) return false;
  const wchar_t* const folders[] = {folder.c_str()};
  NVSDK_NGX_FeatureCommonInfo info = {};
  info.PathListInfo = {folders, 1};
  auto* d3d_device = static_cast<ID3D12Device*>(device.NativeDevice());
  NVSDK_NGX_Result result = NVSDK_NGX_D3D12_Init_with_ProjectID(
      kProjectId, NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0", folder.c_str(), d3d_device, &info,
      NVSDK_NGX_Version_API);
  if (NVSDK_NGX_SUCCEED(result)) device.AtShutdown([this, d3d_device] { Shutdown(d3d_device); });
  NVSDK_NGX_Parameter* capabilities = nullptr;
  int available = 0;
  if (NVSDK_NGX_SUCCEED(result)) {
    result = NVSDK_NGX_D3D12_GetCapabilityParameters(&capabilities);
  }
  if (NVSDK_NGX_SUCCEED(result)) {
    NVSDK_NGX_Parameter_GetI(capabilities, NVSDK_NGX_Parameter_SuperSampling_Available,
                             &available);
    NVSDK_NGX_D3D12_DestroyParameters(capabilities);
  }
  ready_ = available != 0;
  if (!ready_) REXLOG_INFO("DLSS: not on this graphics card ({:08X})", uint32_t(result));
  return ready_;
}

void DlssPass::Shutdown(void* native_device) {
  ready_ = false;
  for (const OldFeature& old : old_features_) old.feature->Release();
  old_features_.clear();
  if (feature_) feature_->Release();
  feature_.reset();
  NVSDK_NGX_D3D12_Shutdown1(static_cast<ID3D12Device*>(native_device));
  REXLOG_INFO("DLSS: shut down");
}

nrhi::TextureView* DlssPass::Upscale(nrhi::Device& device, nrhi::Cmd& cmd,
                                     const TemporalUpscaleInput& input) {
  std::erase_if(old_features_, [&](const OldFeature& old) {
    if (old.submission > device.CompletedSubmission()) return false;
    old.feature->Release();
    return true;
  });
  if (!ready_) return nullptr;
  if (!feature_ || !feature_->IsFor(input)) {
    if (feature_) old_features_.push_back({std::move(feature_), device.CurrentSubmission()});
    feature_ = std::make_shared<Feature>(input.width, input.height, input.output_width,
                                         input.output_height);
    reset_ = true;
  }
  if (feature_->failed ||
      !output_.Resize(device, input.output_width, input.output_height, kOutputFormat,
                      nrhi::kTextureUsageUnorderedAccess)) {
    return nullptr;
  }
  const auto resource = [&](nrhi::TextureView* view) {
    return static_cast<ID3D12Resource*>(device.NativeResource(view));
  };
  const auto now = std::chrono::steady_clock::now();
  const float milliseconds = std::chrono::duration<float, std::milli>(now - last_time_).count();
  last_time_ = now;

  NVSDK_NGX_D3D12_DLSS_Eval_Params desc = {};
  desc.Feature.pInColor = resource(input.color);
  desc.Feature.pInOutput = resource(output_.view);
  desc.pInDepth = resource(input.depth);
  desc.pInMotionVectors = resource(input.motion);
  desc.InJitterOffsetX = input.shift.x;
  desc.InJitterOffsetY = input.shift.y;
  desc.InRenderSubrectDimensions = {input.width, input.height};
  desc.InReset = reset_;
  desc.InMVScaleX = float(input.width);
  desc.InMVScaleY = float(input.height);
  desc.InFrameTimeDeltaInMsec = std::clamp(milliseconds, 1.0f, 100.0f);
  reset_ = false;

  cmd.Barrier(output_.texture, nrhi::ResourceState::kPixelShaderResource,
              nrhi::ResourceState::kUnorderedAccess);
  cmd.FlushBarriers();
  cmd.SetRenderTargets(nullptr, nullptr);
  cmd.RecordNative([desc, feature = feature_](void* native_list) mutable {
    auto* command_list = static_cast<ID3D12GraphicsCommandList*>(native_list);
    if (!feature->created) feature->Create(command_list);
    if (feature->failed) return;
    const NVSDK_NGX_Result result =
        NGX_D3D12_EVALUATE_DLSS_EXT(command_list, feature->handle, feature->parameters, &desc);
    if (NVSDK_NGX_FAILED(result)) {
      feature->failed = true;
      REXLOG_ERROR("DLSS: drawing failed (error {:08X})", uint32_t(result));
    }
  });
  cmd.Barrier(output_.texture, nrhi::ResourceState::kUnorderedAccess,
              nrhi::ResourceState::kPixelShaderResource);
  cmd.FlushBarriers();
  return output_.view;
}

#else

struct DlssPass::Feature {};
bool DlssPass::Init(nrhi::Device&) { return false; }
void DlssPass::Shutdown(void*) {}
nrhi::TextureView* DlssPass::Upscale(nrhi::Device&, nrhi::Cmd&, const TemporalUpscaleInput&) {
  return nullptr;
}

#endif

}  // namespace moto::native

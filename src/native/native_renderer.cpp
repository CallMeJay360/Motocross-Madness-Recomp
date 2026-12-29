// Native renderer: entry point.
//
// Registers the native passes with the SDK (rex/gpu/native_output.h): the 3D
// scene pass and the 2D pass (menus and HUD), which draws on top of it at
// output resolution. The Renderer setting switches both to emulated and back
// while playing. The emulated renderer still runs underneath, and takes over if a
// pass cannot start. See docs/native_renderer_plan.md.
//

#include "native/native.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <fmt/ranges.h>


#include <rex/settings_registry.h>
#include <rex/gpu/native_output.h>
#include <rex/kernel/title_runtime.h>
#include <rex/logging/log_category.h>

#include "aspect_ratio.h"
#include "game_frame.h"
#include "hud_layout.h"
#include "native/graphics_settings.h"
#include "native/ground_redraw.h"
#include "native/resolution.h"
#include "native/scene_capture.h"
#include "native/scene_pass.h"
#include "native/ui_capture.h"
#include "native/ui_pass.h"
#include "native/work_timer.h"
#include "perf_log.h"

namespace moto::native {
namespace {

using rex::gpu::NativeDrawContext;
using rex::gpu::NativeOutputContext;
using rex::gpu::NativeResolveContext;
namespace nrhi = rex::gpu::nrhi;

// Stencil state of one emulated draw, as the GPU used it (see OnDraw).
struct GpuDraw {
  uint32_t primitive;
  uint32_t index_count;
  uint32_t vertex_address;  // vertex fetch 95, the draws' stream 0
  uint32_t stencil_ref_mask;
  uint32_t mode_control;
  uint32_t vertex_control;
  uint32_t color_control;
  uint32_t alpha_ref;
  uint32_t surface_info;
  uint32_t color_mask;  // render target 0's RGBA write bits
  uint32_t blend_control;  // render target 0's RB_BLENDCONTROL
  uint32_t booleans;       // see SceneDraw::booleans
  int32_t depth_bias;
  float depth_bias_slope_scaled;
  // The vertex microcode the GPU ran (see NativeDrawContext::vertex_ucode).
  const uint32_t* vertex_ucode;
  uint32_t vertex_ucode_dwords;
  uint64_t vertex_ucode_hash;
};

// Whether the game's memory may be read. During shutdown the runtime goes
// first and the GPU thread keeps presenting until it is stopped; the memory
// is freed after that.
bool TitleLoaded() {
  const rex::kernel::TitleRuntime* runtime = REX_RUNTIME();
  return runtime && runtime->IsLoaded();
}

struct Renderer {
  UiPass ui_pass;
  UiFrame ui_frame;  // newest captured frame, redrawn until a newer one arrives
  bool initialized = false;
  bool init_failed = false;
  bool enabled = true;  // the 2D pass
  ScenePass scene_pass;
  bool scene_ready = false;
  // Resolves the emulated GPU executed, per physical destination (GPU thread
  // only); matched against the CPU's counts to find a frame's resolve.
  std::unordered_map<uint32_t, uint64_t> resolve_counts;
  // Emulated draws since the last replayed chunk's resolve (GPU thread only).
  std::deque<GpuDraw> gpu_draws;
  // The emulated GPU leaves out what the native renderer draws, from the frame after the
  // first one with a native scene on, and whether it did in this frame.
  bool hides_emulated = false;
  uint32_t frames_since_scene = 1000;  // game frames; before the first, a long time
  bool left_out_draws = false;
  bool native_scene = true;  // the 3D scene pass
  bool native_rendering = true;  // the Renderer setting, as last applied
  uint32_t applied_rate = 0;    // the Frame Rate setting, as last applied

  // The game waits for two vertical blanks each update, so blanks at twice the frame rate
  // make it update that often. It takes effect at once. See true_rate.cpp.
  void ApplyFrameRate() {
    const uint32_t rate = FrameRate();
    if (rate == applied_rate) return;
    applied_rate = rate;
    if (auto set = REX_SETTINGS().SetText("gpu.vblank_rate", std::to_string(rate * 2)); !set) {
      REXLOG_WARN("Frame rate {}: {}", rate, set.error().message);
    } else {
      REXLOG_INFO("Frame rate: {}", rate);
    }
  }

  // Follows the Renderer setting.
  void ApplyRendererSetting() {
    if (native_rendering == NativeRendering()) return;
    native_rendering = NativeRendering();
    enabled = native_scene = native_rendering;
    if (native_scene) scene_pass.DropFrame();
    REXLOG_INFO("Native renderer: {}", native_rendering ? "Native" : "Emulated");
  }

  void DrawHud(const NativeOutputContext& context) {
    context.cmd->ProfileRegion("HUD");
    ui_pass.Draw(context, ui_frame);
    context.cmd->ProfileRegion(nullptr);
  }

  static void ShowBlack(const NativeOutputContext& context) {
    constexpr float kBlack[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    context.cmd->Barrier(context.guest_output, nrhi::ResourceState::kGuestOutput,
                         nrhi::ResourceState::kRenderTarget);
    context.cmd->FlushBarriers();
    context.cmd->ClearRenderTarget(context.guest_output, kBlack);
    context.cmd->Barrier(context.guest_output, nrhi::ResourceState::kRenderTarget,
                         nrhi::ResourceState::kGuestOutput);
    context.cmd->FlushBarriers();
  }

  void PostProcess(const NativeOutputContext& context) {
    moto::UpdatePerfLog(*context.device);
    ApplyRendererSetting();
    ApplyFrameRate();
    if (!initialized && !init_failed) {
      initialized = ui_pass.Init(*context.device);
      init_failed = !initialized;
      REXLOG_INFO("Native renderer: {}", initialized
                                             ? "2D pass ready"
                                             : "2D pass setup failed, staying emulated");
      scene_ready = initialized && scene_pass.Init(*context.device);
      REXLOG_INFO("Native renderer: 3D pass {}", scene_ready ? "ready" : "setup failed");
      // From the next frame on. Needs the 3D pass, which enlarges the
      // emulated image for frames it doesn't draw itself.
      rex::gpu::SetNativeOutputWindowSized(scene_ready);
    }
    SetWindowSize(context.window_width, context.window_height);
    const ScreenFrame frame = CurrentScreenFrame();
    rex::gpu::SetNativeOutputAspect(frame.width, frame.height);
    const bool title_loaded = TitleLoaded();
    const bool active = initialized && enabled && title_loaded;
    const bool native_3d = scene_ready && native_scene && title_loaded;
    SetSceneCaptureActive(native_3d);
    std::vector<ShaderContainer> dropped;  // shaders of chunks that were never replayed
    if (TakePendingShaders(dropped)) scene_pass.KeepShaders(dropped);
    const bool has_scene = native_3d && scene_pass.HasImage();
    if (has_scene) frames_since_scene = 0;
    else ++frames_since_scene;
    if (scene_ready && !has_scene) {
      // Just after a scene ends the emulated GPU shows remains of it, a blue flash: it didn't
      // draw that scene. The game's own picture is black then.
      constexpr uint32_t kFramesOfRemains = 10;
      if (left_out_draws || frames_since_scene <= kFramesOfRemains) ShowBlack(context);
      else scene_pass.EnlargeEmulated(context);
    }
    const bool hid_emulated = hides_emulated;
    hides_emulated = has_scene;
    if (hid_emulated && !native_scene) RedrawGround();
    left_out_draws = false;
    if (native_3d) {
      WorkTimer::EndFrame();
      context.device->TakePictureTimes();
      scene_pass.StartFrame();
      context.cmd->StartPicture();
      scene_pass.Show(context);
      scene_pass.FinishFrame(*context.device);
    } else if (scene_ready) {
      scene_pass.IdleFrame(*context.device);
    }
    SetUiPassState(active, native_3d);
    TakeUiFrame(ui_frame);
    if (active) DrawHud(context);
    if (native_3d) context.cmd->EndPicture();
  }

  // GPU thread, at each emulated draw. The game's D3D doesn't keep the
  // stencil reference and masks where the capture can read them, so the
  // GPU's are kept here and matched to the captured draws at the resolve.
  void OnDraw(const NativeDrawContext& context) {
    if (!scene_ready || !native_scene) return;
    // Only a bound for when no resolve empties the list. A frame at the farthest distances
    // has about 3000 draws, and one missing here is drawn with the wrong vertex shader.
    constexpr size_t kMaxGpuDraws = 16384;
    constexpr uint32_t kStream0Fetch = 31 * 6 + 4;  // vertex fetch 95, first dword
    if (gpu_draws.size() >= kMaxGpuDraws) gpu_draws.pop_front();
    gpu_draws.push_back({context.primitive, context.index_count,
                         context.fetch_constants[kStream0Fetch] & 0x1FFFFFFC,
                         context.stencil_ref_mask,
                         context.pa_su_sc_mode_cntl, context.pa_su_vtx_cntl,
                         context.rb_colorcontrol, context.rb_alpha_ref,
                         context.rb_surface_info, context.rb_color_mask & 0xF, context.rb_blendcontrol0,
                         (context.vertex_booleans & 0xFFFF) | context.pixel_booleans << 16,
                         context.depth_bias, context.depth_bias_slope_scaled,
                         context.vertex_ucode,
                         context.vertex_ucode_dwords, context.vertex_ucode_hash});
  }

  // Whether the emulated GPU can leave out what goes into a target, because all passes
  // that use it are native. What it still draws for the native renderer (reflections in
  // the menu, simulated effects) goes into targets of other widths.
  bool LeavesOut(uint32_t surface_info) {
    // The ground's are for its picture (512 pixels, rounded up to whole tiles), its height
    // map and the compressed copies.
    constexpr uint32_t kNativePitches[] = {kGameFrameWidth, kGameFrameWidth / 2, 1040,  // shadow map
                                           560, 160, 80};
    const uint32_t pitch = surface_info & 0x3FFF;
    if (!hides_emulated || std::ranges::find(kNativePitches, pitch) == std::end(kNativePitches)) {
      return false;
    }
    left_out_draws = true;
    return true;
  }

  void ApplyGpuState(SceneChunk& chunk) {
    constexpr uint32_t kPrimitiveTriangleList = 4;
    auto next = gpu_draws.begin();
    for (SceneDraw& draw : chunk.draws) {
      const uint32_t primitive =
          draw.generated_primitive ? draw.generated_primitive : kPrimitiveTriangleList;
      auto match = std::find_if(next, gpu_draws.end(), [&](const GpuDraw& gpu) {
        return gpu.primitive == primitive && gpu.index_count == draw.index_count &&
               gpu.vertex_address == draw.vertex_address;
      });
      if (match == gpu_draws.end()) {
        continue;
      }
      draw.stencil_ref_mask = match->stencil_ref_mask;
      draw.mode_control = match->mode_control;
      draw.vertex_control = match->vertex_control;
      draw.color_control = match->color_control;
      std::memcpy(&draw.alpha_ref, &match->alpha_ref, sizeof(draw.alpha_ref));
      draw.surface_info = match->surface_info;
      draw.booleans = match->booleans;
      draw.depth_bias = match->depth_bias;
      draw.depth_bias_slope_scaled = match->depth_bias_slope_scaled;
      draw.color_mask = match->color_mask;
      // The device keeps separate alpha factors even when separate alpha
      // blending is off; the GPU then blends alpha with the colour factors
      // (transparent draws wrote their raw alpha instead). One-zero-add for
      // both is no blending.
      constexpr uint32_t kBlendOff = 0x00010001;
      draw.blend_control = match->blend_control;
      draw.blend_enable = match->blend_control != kBlendOff;
      // Direct3D patches a vertex shader's fetches for each vertex
      // declaration (morph target streams, for one); the object's copy is
      // only one of them, so the draw uses the microcode the GPU ran.
      if (match->vertex_ucode) {
        draw.vertex_shader = scene_pass.WithMicrocode(draw.vertex_shader, match->vertex_ucode,
                                                      match->vertex_ucode_dwords,
                                                      match->vertex_ucode_hash);
      }
      next = match + 1;
    }
    gpu_draws.clear();
  }

  // GPU thread, after each emulated resolve: a captured chunk is replayed
  // when the resolve that ends it runs (see TakeSceneChunk).
  void OnResolve(const NativeResolveContext& context) {
    const uint64_t count = ++resolve_counts[context.written_address];
    scene_pass.ForgetGround(context.written_address);
    SceneChunk chunk;
    if (!TakeSceneChunk(context.written_address, count, chunk)) return;
    scene_pass.KeepShaders(chunk.new_shaders);
    ApplyGpuState(chunk);
    constexpr uint32_t kCopyDestSwap = 1u << 24;  // RB_COPY_DEST_INFO.copy_dest_swap
    chunk.resolve.swap_red_blue = (context.copy_dest_info & kCopyDestSwap) != 0;
    if (!scene_ready || !TitleLoaded()) return;
    if (native_scene) {
      scene_pass.Prepare(*context.device, *context.cmd, std::move(chunk));
    }
  }
};

Renderer g_renderer;

void PostProcessCallback(const NativeOutputContext& context, void* /*user_data*/) {
  g_renderer.PostProcess(context);
}

void ResolveCallback(const NativeResolveContext& context, void* /*user_data*/) {
  g_renderer.OnResolve(context);
}

void DrawCallback(const NativeDrawContext& context, void* /*user_data*/) {
  g_renderer.OnDraw(context);
}

bool TargetFilterCallback(uint32_t surface_info, void* /*user_data*/) {
  return g_renderer.LeavesOut(surface_info);
}

const bool g_registered = [] {
    rex::gpu::SetNativeOutputPostProcessor(&PostProcessCallback, nullptr);
  // Registered before the game runs: the GPU-side resolve counts must start
  // together with the CPU-side ones.
  rex::gpu::SetNativeResolveHandler(&ResolveCallback, nullptr);
  rex::gpu::SetNativeDrawObserver(&DrawCallback, nullptr);
  rex::gpu::SetNativeTargetFilter(&TargetFilterCallback, nullptr);
  return true;
}();

}  // namespace

}  // namespace moto::native

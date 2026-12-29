// Native renderer: the 3D frame pass.
//
// Replays captured chunks (scene_capture.h) natively: the 3D scene and the
// post-processing chain, with the game's own shaders translated to DXIL
// (shader_translator.h). Render memory is mirrored by native targets, one
// color and depth texture pair per game surface, and resolves copy them into
// native textures that later draws sample in place of the emulated ones. The
// frame's last full-size resolve is what Present shows.
//
// Screen-sized passes render at the resolution multiplier (resolution.h), the
// sun's shadow map at the shadow quality (graphics_settings.h).
// Sizes named "guest" are the game's own; textures may be larger or smaller.

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <unordered_map>

#include <rex/gpu/native_output.h>
#include <rex/gpu/native_rhi.h>

#include "native/ambient_occlusion.h"
#include "native/dlss_pass.h"
#include "native/fsr1_pass.h"
#include "native/fsr3_pass.h"
#include "native/hbao_plus.h"
#include "native/index_memory.h"
#include "native/graphics_settings.h"
#include "native/draw_match.h"
#include "native/motion_vectors.h"
#include "native/scene_capture.h"
#include "native/ground_copy.h"
#include "native/sharpen_pass.h"
#include "native/resolve_bridge.h"
#include "native/temporal_aa.h"
#include "native/ui_textures.h"
#include "native/upload_pool.h"

namespace moto::native {

class ScenePass {
 public:
  ScenePass();
  ~ScenePass();
  bool Init(rex::gpu::nrhi::Device& device);
  // Stores the shaders first seen in a captured chunk (call for every chunk
  // taken, replayed or not: each shader arrives only once).
  // The emulated GPU finished a resolve to this address: a ground texture kept from
  // before is outdated, unless Prepare draws the new one.
  void ForgetGround(uint32_t address);
  void KeepShaders(std::vector<ShaderContainer>& shaders);
  // The container of shader `hash` with its microcode replaced by `ucode`
  // (host byte order); returns the new container's hash, `hash` itself if
  // the microcode is the same or doesn't fit.
  uint64_t WithMicrocode(uint64_t hash, const uint32_t* ucode, uint32_t dwords,
                         uint64_t ucode_hash);

  // Per presented frame while the preview is off (writes pending dumps).
  void IdleFrame(rex::gpu::nrhi::Device& device);
  // Gathers what a captured chunk needs to be drawn: shaders, buffers and
  // textures (GPU thread, at the emulated resolve that ends it, while guest
  // memory still holds the chunk's data). Present draws the frame's chunks.
  void Prepare(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd, SceneChunk captured);
  // Enlarges the emulated image, which covers only a corner of a larger
  // output, to the whole output. For frames native 3D doesn't cover.
  void EnlargeEmulated(const rex::gpu::NativeOutputContext& context);
  // Whether the frame has a native image for Present to show.
  bool HasImage() const { return building_.image != nullptr; }
  // At the guest swap: the prepared frame becomes the one to show.
  void StartFrame();
  // Draws the frame, then its final image onto the presented output.
  void Show(const rex::gpu::NativeOutputContext& context);
  // At the guest swap, after Show: frees what's unused, takes over changed
  // settings.
  void FinishFrame(rex::gpu::nrhi::Device& device);
  // Forgets all prepared frames. Until there is a new one, the emulated output
  // shows.
  void DropFrame();

 private:
  // A copy of an index buffer of the game.
  struct GuestIndices {
    IndexMemory::Piece piece;
    uint64_t content_hash = 0;
    uint64_t last_used_chunk = 0;
    uint64_t last_used_frame = 0;
  };

  // Host index buffers for non-indexed draws, one per primitive kind. Each
  // holds a fixed pattern, so any draw uses a prefix; it only ever grows.
  struct GeneratedIndices {
    rex::gpu::nrhi::Buffer* buffer = nullptr;
    uint32_t vertex_capacity = 0;
  };

  // A game surface's native mirror: color, kept in the render-target state,
  // or depth (read as R32_FLOAT), kept in depth-write, except while a
  // resolve reads it.
  struct Surface {
    rex::gpu::nrhi::Texture* texture = nullptr;
    rex::gpu::nrhi::TextureView* view = nullptr;
    rex::gpu::nrhi::TextureView* swapped_view = nullptr;  // red and blue exchanged
    uint32_t guest_width = 0;
    uint32_t guest_height = 0;
  };

  // Pixels per guest pixel. The axes differ when the screen isn't 16:9: the
  // game's 1280x720 frame covers all of it.
  struct Scale {
    float x = 1.0f;
    float y = 1.0f;
    bool operator==(const Scale&) const = default;
  };

  // What sets the size a pass renders at.
  enum class PassSize : uint8_t {
    kGame,    // always the game's own size
    kScreen,  // the resolution multiplier
    kShadow,  // the shadow quality
  };
  static PassSize PassSizeOf(uint32_t guest_width, uint32_t guest_height);
  Scale ScaleOf(PassSize pass) const;

  // The surfaces bound for the steps being replayed; depth may be null.
  struct Target {
    Surface* color = nullptr;
    Surface* depth = nullptr;
  };

  // A native copy of one resolve destination, at one size and format. Kept
  // in the pixel-shader-resource state.
  struct Resolved {
    rex::gpu::nrhi::Texture* texture = nullptr;
    rex::gpu::nrhi::TextureView* plain_view = nullptr;
    rex::gpu::nrhi::TextureView* swapped_view = nullptr;  // for presenting swapped resolves
    std::unordered_map<uint32_t, rex::gpu::nrhi::TextureView*> views;  // by fetch swizzle
    uint32_t guest_width = 0;
    uint32_t guest_height = 0;
    PassSize pass = PassSize::kGame;
    // The same image at guest size, made when a fixed-size pass samples a
    // larger one: those passes read a few texels around each point, and would
    // skip most of a larger image.
    std::unique_ptr<Resolved> reduced;
    bool reduced_current = false;
    uint64_t planned_frame = 0;  // the frame_ whose passes last write it
    bool ground = false;         // kept until the game draws it again
    uint64_t shown_frame = 0;    // the frame_ that last read it
  };

  struct PreparedChunk;
  // One game frame, ready to be drawn.
  struct Frame {
    std::vector<std::unique_ptr<PreparedChunk>> chunks;
    // Its final image, the last full-size color resolve, or nullptr.
    rex::gpu::nrhi::TextureView* image = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
  };
  void DrawChunk(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd,
                 const PreparedChunk& prepared);
  // The constants of all the chunk's draws, or nullptr. with_motion: also those
  // of the picture before, for the draws in prepared.moving.
  rex::gpu::nrhi::Buffer* UploadConstants(rex::gpu::nrhi::Device& device,
                                          const PreparedChunk& prepared,
                                          bool with_motion);
  // Whether something uses the motion vectors.
  bool NeedsMotion() const {
    return UsesTemporalUpscaling() ||
           CurrentAntiAliasing() == AntiAliasing::kTaa;
  }
  // The next picture has nothing to do with the earlier ones.
  void ForgetPictures() {
    taa_.Forget();
    fsr3_.Forget();
    dlss_.Forget();
  }
  // Enlarges the picture out of several with FSR 3 or DLSS, to at least the given
  // size. Returns nullptr if there are no motion vectors for it or it can't.
  rex::gpu::nrhi::TextureView* UpscaleFromSeveral(rex::gpu::nrhi::Device& device,
                                                  rex::gpu::nrhi::Cmd& cmd,
                                                  rex::gpu::nrhi::TextureView* picture,
                                                  uint32_t width, uint32_t height);
  // Fills the motion vectors with the camera's part. depth: the world's, readable
  // by pixel shaders. False if there are none for this picture.
  bool DrawCameraMotion(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd,
                        const PreparedChunk& prepared, rex::gpu::nrhi::TextureView* depth);
  // Whether the draw is seen through the camera; full-screen passes aren't.
  bool HasPerspective(const SceneChunk& chunk, const SceneDraw& draw) const;
  // Draws a moving object's motion, or nullptr.
  rex::gpu::nrhi::Pipeline* MotionPipelineFor(rex::gpu::nrhi::Device& device,
                                              const SceneDraw& draw);

  // Returns the buffer and sets index_count for the draw, or nullptr.
  rex::gpu::nrhi::Buffer* GeneratedIndicesFor(rex::gpu::nrhi::Device& device, uint32_t primitive,
                                              uint32_t vertex_count, uint32_t& index_count);

  rex::gpu::nrhi::Shader* ShaderFor(rex::gpu::nrhi::Device& device, uint64_t hash,
                                    uint32_t spec_constants);
  // pixel_spec: kSpec* options; depth_control: usually the draw's own.
  rex::gpu::nrhi::Pipeline* PipelineFor(rex::gpu::nrhi::Device& device, const SceneDraw& draw,
                                        bool depth_target, rex::gpu::nrhi::Format color_format,
                                        uint32_t pixel_spec, uint32_t depth_control);
  IndexMemory::Piece GuestIndicesFor(rex::gpu::nrhi::Device& device, uint32_t address,
                                     uint32_t size, uint32_t endian);
  // The texture a draw samples: a native resolve result, the bridge's copy
  // of an emulated one, or a texture from guest RAM (2D, cube or 3D, as the
  // fetch constant says). nullptr if none applies. source, if given,
  // receives 'N' (native resolve), 'E' (emulated resolve) or 'G' (guest RAM).
  // pass: the size of the pass the draw belongs to. reduced_inputs: receives
  // the result to reduce before drawing, if the view is of its reduced copy.
  rex::gpu::nrhi::TextureView* TextureFor(rex::gpu::nrhi::Device& device,
                                          rex::gpu::nrhi::Cmd& cmd, const uint32_t fetch[6],
                                          PassSize pass, std::vector<Resolved*>* reduced_inputs,
                                          char* source = nullptr);
  // The native result a fetch constant reads, or nullptr.
  Resolved* ResolvedAt(const uint32_t fetch[6]);
  rex::gpu::nrhi::TextureView* NativeResolvedFor(rex::gpu::nrhi::Device& device,
                                                 const uint32_t fetch[6], PassSize pass,
                                                 std::vector<Resolved*>* reduced_inputs);
  // Creates entry's texture and views.
  static bool CreateResolved(rex::gpu::nrhi::Device& device, Resolved& entry, uint32_t width,
                             uint32_t height, rex::gpu::nrhi::Format format,
                      uint32_t levels = 1);
  static void DestroyResolved(rex::gpu::nrhi::Device& device, Resolved& entry);
  static bool CreateReduced(rex::gpu::nrhi::Device& device, Resolved& entry);
  // Brings entry.reduced up to date.
  void Reduce(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd, Resolved& entry);
  void AdaptConstants(const ShaderContainer* shader, float* constants, const Scale& scale) const;
  // Takes over a changed resolution multiplier or aspect ratio: drops what the
  // old one sized.
  void UpdateScale(rex::gpu::nrhi::Device& device);
  // The same for the shadow quality.
  void UpdateShadowQuality(rex::gpu::nrhi::Device& device);
  // Frees the surfaces and resolve results of passes of one size.
  void DropPassImages(rex::gpu::nrhi::Device& device, PassSize pass);
  // The same for the anisotropic filtering choice.
  void UpdateFiltering(rex::gpu::nrhi::Device& device);
  rex::gpu::nrhi::SamplerTable* SamplersFor(rex::gpu::nrhi::Device& device, uint32_t anisotropy);
  // format: the native color format, ignored for depth.
  Surface* SurfaceFor(rex::gpu::nrhi::Device& device, uint32_t edram, uint32_t width,
                      uint32_t height, bool depth, rex::gpu::nrhi::Format format,
                      PassSize pass);
  // Key into color_surfaces_ or depth_surfaces_.
  uint64_t SurfaceKey(uint32_t edram, bool depth, rex::gpu::nrhi::Format format,
                      PassSize pass) const;
  Target TargetFor(rex::gpu::nrhi::Device& device, const SceneTarget& target, PassSize pass);
  // Darkens the target by its ambient occlusion, once per frame. Unbinds it.
  void DrawAmbientOcclusion(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd,
                            const Target& target, const SceneChunk& chunk);
  // Copies the target's color, or its depth, for reflections to search. Unbinds
  // the target.
  void CopyWorldColor(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd,
                      const Target& target);
  void CopyWorldDepth(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd,
                      const Target& target);
  // Copies a surface into an image of its size. from_state: the surface's, kept.
  void CopySurface(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd, const Surface& from,
                   rex::gpu::nrhi::ResourceState from_state, const EffectImage& to);
  void ClearTarget(rex::gpu::nrhi::Cmd& cmd, const SceneTarget& target, const SceneClear& clear,
                   PassSize pass);
  // The native copy a resolve writes, created if needed, or nullptr.
  Resolved* ResolvedFor(rex::gpu::nrhi::Device& device, const SceneResolve& resolve,
                        PassSize pass);
  // While preparing: from here on, draws that sample the destination get this
  // resolve's result.
  // The game draws new ground over tiles that left the view, but the frames kept here may
  // still show those: gives the resolve another texture if so.
  void KeepShownGround(rex::gpu::nrhi::Device& device, const PreparedChunk& prepared);
  // Returns false if the picture to copy was drawn by the emulated GPU.
  bool CopyGround(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd,
                  const PreparedChunk& prepared);
  // PlanResolve for ground just drawn, which stays until the game draws it again.
  void PlanGround(rex::gpu::nrhi::Device& device, const PreparedChunk& prepared);
  void PlanResolve(rex::gpu::nrhi::Device& device, const SceneResolve& resolve, PassSize pass);
  void Resolve(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd, const Target& source,
               const SceneResolve& resolve, PassSize pass);
  enum class CopyKind : uint32_t {
    kSamePixels,  // pixel for pixel, from the top left corner
    kResize,      // the whole source, averaging pixels when it shrinks
    kPickPixels,  // the whole source, one pixel each (depth, which can't be averaged)
    kPresent,     // kResize, then the guest's gamma ramp
    kCount,
  };
  // Draws a full-screen triangle sampling source into the bound target.
  void Copy(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd,
            rex::gpu::nrhi::TextureView* source, rex::gpu::nrhi::Format format, CopyKind kind,
            uint32_t width, uint32_t height, rex::gpu::nrhi::TextureView* ramp = nullptr);
  // Draws the picture into the image at this size. Returns its view, readable by pixel
  // shaders, or nullptr.
  rex::gpu::nrhi::TextureView* CopyInto(EffectImage& image, rex::gpu::nrhi::Device& device,
                                        rex::gpu::nrhi::Cmd& cmd,
                                        rex::gpu::nrhi::TextureView* source, uint32_t width,
                                        uint32_t height);
  rex::gpu::nrhi::TextureView* GammaRampFor(const rex::gpu::NativeOutputContext& context);
  bool InitCopy(rex::gpu::nrhi::Device& device);
  // Fills the 1x1 fallback textures once.
  void EnsureFallbacks(rex::gpu::nrhi::Device& device, rex::gpu::nrhi::Cmd& cmd);
  void EndFrame(rex::gpu::nrhi::Device& device);

  rex::gpu::nrhi::BindingLayout* layout_ = nullptr;
  std::unordered_map<uint32_t, rex::gpu::nrhi::SamplerTable*> sampler_tables_;  // by anisotropy
  rex::gpu::nrhi::SamplerTable* samplers_ = nullptr;                            // the one in use
  uint32_t anisotropy_ = 0;                                                     // 0: none yet
  rex::gpu::nrhi::Shader* rectangle_gs_ = nullptr;  // completes rectangle lists
  static constexpr rex::gpu::nrhi::Format kDepthFormat = rex::gpu::nrhi::Format::kD32_FLOAT_S8;
  Scale shape_;  // the 1x frame's size relative to 1280x720
  Scale scale_;  // shape_ times RenderScale
  Scale output_scale_;  // shape_ times OutputScale, what FSR 3.1 and DLSS enlarge to
  int32_t texture_bias_ = 0;  // keeps textures as sharp as at that size, see SamplerIndex
  uint32_t shadow_map_size_ = kGameShadowMapSize;
  uint32_t sun_shadow_fetch_[6] = {};  // fetch constant of the sun's shadow map, once seen
  // By EDRAM key (SceneTarget::edram; 0 = none set) and pass size.
  std::unordered_map<uint64_t, Surface> color_surfaces_;  // by format too
  std::unordered_map<uint64_t, Surface> depth_surfaces_;
  // Resolve results: by (destination, guest width, height, format), and the one
  // each destination holds now.
  std::unordered_map<uint64_t, Resolved> resolved_;
  std::unordered_map<uint32_t, Resolved*> resolved_current_;
  UploadPool uploads_{rex::gpu::nrhi::BufferDesc{}.bind_class};  // for UploadConstants
  Frame building_;   // the game frame being prepared
  Frame current_;    // the one on screen
  Frame previous_;   // the one before, for the motion vectors
  bool shown_ = false;     // the current frame was shown
  bool matched_ = false;   // current_'s draws have their counterparts in previous_
  Fsr1Pass fsr1_;
  Fsr3Pass fsr3_;
  DlssPass dlss_;
  UpscaleDepthPass upscale_depth_;
  WorldDepth depth_range_;  // of the motion vectors' picture
  SharpenPass sharpen_;
  GroundCopyPass ground_copy_;
  std::vector<Resolved> spare_ground_;  // see KeepShownGround
  EffectImage resized_;        // the picture at the screen's size, for sharpening
  EffectImage upscale_color_;  // the picture as FSR 3 and DLSS read it
  TemporalAaPass taa_;
  TemporalAaPass::Shift shift_;  // of the picture being drawn
  uint32_t shadow_noise_ = 0;  // which dots soft shadows use, see shadow_filter.h
  SsaoPass ssao_;
  MotionPass motion_;
  rex::gpu::nrhi::Shader* moving_ps_ = nullptr;
  std::unordered_map<uint64_t, rex::gpu::nrhi::Pipeline*> motion_pipelines_;  // by shader, culling
  bool motion_drawn_ = false;   // for the picture shown last
  HbaoPlusPass hbao_plus_;
  bool world_drawn_ = false;  // prepared this frame, see Prepare
  // The finished world, for reflections; copied is per prepared frame. The color is copied
  // again before water and glass, as the sky is drawn just ahead of them.
  EffectImage world_color_;
  EffectImage world_depth_;  // as stored, not meters
  bool world_copied_ = false;
  EffectImage found_reflections_;  // below full resolution, see reflections.h

  // The emulated image at its own size, for EnlargeEmulated.
  rex::gpu::nrhi::Texture* emulated_ = nullptr;
  rex::gpu::nrhi::TextureView* emulated_view_ = nullptr;

  // Copies: a full-screen triangle sampling one texture, see CopyKind.
  rex::gpu::nrhi::BindingLayout* copy_layout_ = nullptr;
  rex::gpu::nrhi::Shader* copy_vs_ = nullptr;
  std::array<rex::gpu::nrhi::Shader*, size_t(CopyKind::kCount)> copy_ps_{};
  std::unordered_map<uint32_t, rex::gpu::nrhi::Pipeline*> copy_pipelines_;  // by format, kind
  rex::gpu::nrhi::Texture* gamma_ramp_ = nullptr;  // 256x1, see GammaRampFor
  rex::gpu::nrhi::TextureView* gamma_ramp_view_ = nullptr;
  std::array<uint32_t, 256> gamma_ramp_data_{};
  bool gamma_ramp_uploaded_ = false;
  bool pwl_ramp_warned_ = false;

  rex::gpu::nrhi::Texture* white_[3] = {};  // 2D, 3D, cube fallbacks
  rex::gpu::nrhi::TextureView* white_views_[3] = {};
  bool white_uploaded_ = false;

  std::unordered_map<uint64_t, ShaderContainer> containers_;     // by hash
  // WithMicrocode results, by container hash ^ microcode hash.
  std::unordered_map<uint64_t, uint64_t> microcode_variants_;
  std::unordered_map<uint64_t, rex::gpu::nrhi::Shader*> shaders_;  // by hash + options
  struct PipelineKey {
    uint64_t vertex_shader;
    uint64_t pixel_shader;
    uint32_t blend_control;  // 0 when blending is off
    bool blend_enable;
    uint32_t color_mask;
    uint32_t depth_control;  // the bits that shape the depth-stencil state
    uint32_t stencil_masks;  // RB_STENCILREFMASK read and write masks
    bool rectangle;          // rectangle list (geometry shader)
    bool depth_target;       // drawn with a depth surface bound
    uint32_t cull;           // PA_SU_SC_MODE_CNTL cull and face bits
    rex::gpu::nrhi::Format color_format;
    uint32_t pixel_spec;     // pixel shader spec constants (alpha test)
    int32_t depth_bias;
    float depth_bias_slope_scaled;
    bool operator==(const PipelineKey&) const = default;
  };
  struct PipelineKeyHash {
    size_t operator()(const PipelineKey& k) const {
      return size_t(k.vertex_shader ^ (k.pixel_shader * 31) ^
                    ((uint64_t(k.blend_control) << 6 | k.color_mask << 2 | k.blend_enable << 1 |
                      uint64_t(k.rectangle) | uint64_t(k.depth_target) << 32 |
                      uint64_t(k.depth_control) << 40 ^ uint64_t(k.stencil_masks) << 8 ^
                      uint64_t(k.cull) << 36 ^ uint64_t(k.color_format) << 48 ^
                      uint64_t(k.pixel_spec) << 56 ^ uint64_t(uint32_t(k.depth_bias)) << 20) *
                     0x9E3779B97F4A7C15ull));
    }
  };
  std::unordered_map<PipelineKey, rex::gpu::nrhi::Pipeline*, PipelineKeyHash> pipelines_;
  IndexMemory index_memory_;
  std::unordered_map<uint64_t, GuestIndices> guest_indices_;
  std::unordered_map<uint32_t, GeneratedIndices> generated_indices_;  // by Xenos primitive
  UiTextureCache textures_{/*small_changes=*/false};
  ResolvedTextureCache resolved_textures_;
  uint64_t chunk_ = 1;  // replayed chunks; guest buffers are rechecked once per chunk
  uint64_t frame_ = 1;  // presented frames; unused buffers are freed after a while
  static constexpr uint32_t kIdentitySwizzle = 0 | 1 << 3 | 2 << 6 | 3 << 9;  // xyzw
};

}  // namespace moto::native

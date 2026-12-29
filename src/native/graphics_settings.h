// Native renderer: graphics choices the Recomp Settings menu will offer.
//
// Each is read every frame, so a change shows at once. The first choice is
// always what the game itself does.

#pragma once

#include <cstdint>

namespace moto::native {

// Which renderer draws the game: ours (native), or the emulated Xbox 360 GPU. Any
// thread. Starts native.
bool NativeRendering();
void SetNativeRendering(bool native);

// Anisotropic filtering: keeps textures sharp where they are seen at a flat
// angle, like the ground ahead. 1 (the game never asks for any), 2, 4, 8 or
// 16 samples. Any thread. Starts at 1.
uint32_t AnisotropicFiltering();
void SetAnisotropicFiltering(uint32_t samples);

// Anti-aliasing: smooths jagged edges. The game runs SMAA on the finished
// picture and on its particles; off leaves the raw image; TAA blends several
// pictures (temporal_aa.h). Any thread. Starts with the game's.
enum class AntiAliasing : uint32_t { kOff, kGame, kTaa };
AntiAliasing CurrentAntiAliasing();
void SetAntiAliasing(AntiAliasing kind);

// Ambient occlusion: darkens creases and the ground under objects. Any thread.
// Starts off (the game has none).
enum class AmbientOcclusion : uint32_t { kOff, kSsao, kHbaoPlus };
AmbientOcclusion CurrentAmbientOcclusion();
void SetAmbientOcclusion(AmbientOcclusion kind);
const char* AmbientOcclusionName();

// How strong it is: 1 is normal. Starts at 1.
float AmbientOcclusionIntensity();
void SetAmbientOcclusionPercent(int percent);

// Screen space reflections on shiny surfaces and water (reflections.h). Any
// thread. The number is how many pixels across share one result on what reflects; a lower
// choice also searches less (ReflectionSteps). Starts off.
enum class Reflections : uint32_t { kGame = 0, kFull = 1, kHalf = 2, kQuarter = 4 };
Reflections ScreenReflections();
void SetScreenReflections(Reflections choice);

constexpr uint32_t kGameShadowMapSize = 1024;

// Shadow quality: width and height of the sun's shadow map in texels, 1024
// (the game's), 2048 or 4096. Any thread. Starts at 1024.
uint32_t ShadowMapSize();
void SetShadowMapSize(uint32_t size);

// Shadow distance: how many meters ahead sun shadows reach, 0 for the game's
// own (165-185 while riding). Any thread; the game's shadow camera reads it every frame
// (src/sun_shadow.cpp). Starts at 0.
float ShadowDistance();
void SetShadowDistance(float meters);

// Prop draw distance: how much further than the game scenery objects are drawn
// and keep their detail, 1 for the game's own. Any thread; read for every object
// (src/prop_distance.cpp). Starts at 1.
float PropDistanceScale();
void SetPropDistanceScale(float scale);

// Crowd distance: the same for the spectators. Starts at 1.
float CrowdDistanceScale();
void SetCrowdDistanceScale(float scale);

// Grass distance: the same for grass. Starts at 1.
float GrassDistanceScale();
void SetGrassDistanceScale(float scale);

// Whether grass is drawn. Any thread. Starts on.
bool GrassEnabled();
void SetGrassEnabled(bool enabled);

// Shadow filtering: how the edges of sun shadows are smoothed. Any thread.
// Starts with the game's. The numbers are used by the shaders.
enum class ShadowFilter : uint32_t {
  kGame = 0,   // blends 4 neighbouring texels
  kSharp = 1,  // the same with a crisper edge
  kSoft = 2,   // evenly soft
  kPcss = 3,   // softer the further a shadow is from what casts it
};
ShadowFilter CurrentShadowFilter();
void SetShadowFilter(ShadowFilter filter);

// Frame rate: how many times a second the game updates and shows a frame. Any
// thread. Starts with the game's 30.
constexpr uint32_t kGameFrameRate = 30;
uint32_t FrameRate();
void SetFrameRate(uint32_t rate);


// Upscaling: how the 3D picture is enlarged when its resolution is below the
// screen's. The game stretches it; FSR1 keeps edges crisp; FSR 3.1 and DLSS find back
// detail from several pictures (fsr3_pass.h, dlss_pass.h) and take the place of
// anti-aliasing, also at the screen's resolution. Any thread. Starts with the game's.
enum class Upscaling : uint32_t { kGame, kFsr1, kFsr3, kDlss };
Upscaling CurrentUpscaling();  // the game's if the choice isn't available
void SetUpscaling(Upscaling kind);
bool UsesTemporalUpscaling();  // FSR 3.1 or DLSS

// What this computer can do (DLSS needs an NVIDIA RTX card). Set by the renderer.
void SetUpscalingAvailable(Upscaling kind);
bool UpscalingAvailable(Upscaling kind);

// Sharpening of the finished 3D picture, whatever the anti-aliasing and
// upscaling (sharpen_pass.h). A picture below the screen's size is then enlarged by
// FSR1, as sharpening a plain stretch looks blocky. 0 for none, as in the game, to 1. Any thread.
// Starts at 0.
float Sharpening();
void SetSharpeningPercent(int percent);

}  // namespace moto::native

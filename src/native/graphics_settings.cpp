// Native renderer: graphics choices. See graphics_settings.h.

#include "native/graphics_settings.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <iterator>

namespace moto::native {
namespace {

std::atomic<bool> g_native_rendering{true};

constexpr uint32_t kMaxAnisotropy = 16;
constexpr uint32_t kMaxShadowMapSize = 4096;

std::atomic<uint32_t>& Anisotropy() {
  static std::atomic<uint32_t> samples = 1;
  return samples;
}

constexpr const char* kAmbientOcclusionNames[] = {"Off (Game)", "SSAO", "HBAO+"};

std::atomic<uint32_t>& AmbientOcclusionChoice() {
  static std::atomic<uint32_t> choice = 0;
  return choice;
}

constexpr int kNormalIntensity = 100;  // percent
constexpr int kMostIntensity = 200;

std::atomic<int>& AmbientOcclusionPercent() {
  static std::atomic<int> percent = kNormalIntensity;
  return percent;
}

constexpr uint32_t kMaxFrameRate = 120;

std::atomic<uint32_t>& FrameRateChoice() {
  static std::atomic<uint32_t> rate = kGameFrameRate;
  return rate;
}

std::atomic<Reflections>& ScreenReflectionsChoice() {
  static std::atomic<Reflections> choice = Reflections::kGame;
  return choice;
}

std::atomic<uint32_t>& AntiAliasingChoice() {
  static std::atomic<uint32_t> choice = uint32_t(AntiAliasing::kGame);
  return choice;
}

std::atomic<uint32_t>& ShadowMapChoice() {
  static std::atomic<uint32_t> size = kGameShadowMapSize;
  return size;
}

// The game's own reach is up to 370 m in wide shots; its shadow camera isn't
// made for much more.
constexpr float kShadowDistances[] = {0.0f, 250.0f, 400.0f};

std::atomic<float>& ShadowDistanceMeters() {
  static std::atomic<float> meters = 0.0f;
  return meters;
}

// Prop, crowd and grass distance, as multiples of the game's.
constexpr float kDistanceScales[] = {1.0f, 1.5f, 2.0f, 3.0f};

std::atomic<float>& PropDistance() {
  static std::atomic<float> scale = 1.0f;
  return scale;
}

std::atomic<float>& CrowdDistance() {
  static std::atomic<float> scale = 1.0f;
  return scale;
}

std::atomic<float>& GrassDistance() {
  static std::atomic<float> scale = 1.0f;
  return scale;
}

std::atomic<bool>& Grass() {
  static std::atomic<bool> enabled = true;
  return enabled;
}

constexpr uint32_t kShadowFilterCount = uint32_t(ShadowFilter::kPcss) + 1;

std::atomic<uint32_t>& ShadowFilterChoice() {
  static std::atomic<uint32_t> filter = 0;
  return filter;
}

constexpr uint32_t kUpscalingCount = uint32_t(Upscaling::kDlss) + 1;

// By number; the renderer adds what this computer can do.
std::atomic<uint32_t> g_upscaling_available = 1u << uint32_t(Upscaling::kGame);

std::atomic<uint32_t>& UpscalingChoice() {
  static std::atomic<uint32_t> choice = 0;
  return choice;
}

constexpr int kSharpeningStep = 20;  // percent, of the dev key

std::atomic<int>& SharpeningPercent() {
  static std::atomic<int> percent = 0;
  return percent;
}

}  // namespace

bool NativeRendering() { return g_native_rendering.load(std::memory_order_relaxed); }

void SetNativeRendering(bool native) {
  g_native_rendering.store(native, std::memory_order_relaxed);
}

uint32_t AnisotropicFiltering() { return Anisotropy().load(std::memory_order_relaxed); }

void SetAnisotropicFiltering(uint32_t samples) {
  Anisotropy().store(samples, std::memory_order_relaxed);
}

AmbientOcclusion CurrentAmbientOcclusion() {
  return AmbientOcclusion(AmbientOcclusionChoice().load(std::memory_order_relaxed));
}

void SetAmbientOcclusion(AmbientOcclusion kind) {
  AmbientOcclusionChoice().store(uint32_t(kind), std::memory_order_relaxed);
}

const char* AmbientOcclusionName() {
  return kAmbientOcclusionNames[uint32_t(CurrentAmbientOcclusion())];
}

float AmbientOcclusionIntensity() {
  return float(AmbientOcclusionPercent().load(std::memory_order_relaxed)) / kNormalIntensity;
}

void SetAmbientOcclusionPercent(int percent) {
  AmbientOcclusionPercent().store(percent, std::memory_order_relaxed);
}

Reflections ScreenReflections() {
  return ScreenReflectionsChoice().load(std::memory_order_relaxed);
}

void SetScreenReflections(Reflections choice) {
  ScreenReflectionsChoice().store(choice, std::memory_order_relaxed);
}

uint32_t FrameRate() { return FrameRateChoice().load(std::memory_order_relaxed); }

void SetFrameRate(uint32_t rate) { FrameRateChoice().store(rate, std::memory_order_relaxed); }

AntiAliasing CurrentAntiAliasing() {
  return AntiAliasing(AntiAliasingChoice().load(std::memory_order_relaxed));
}

void SetAntiAliasing(AntiAliasing kind) {
  AntiAliasingChoice().store(uint32_t(kind), std::memory_order_relaxed);
}

uint32_t ShadowMapSize() { return ShadowMapChoice().load(std::memory_order_relaxed); }

void SetShadowMapSize(uint32_t size) { ShadowMapChoice().store(size, std::memory_order_relaxed); }

float PropDistanceScale() { return PropDistance().load(std::memory_order_relaxed); }

void SetPropDistanceScale(float scale) {
  PropDistance().store(scale, std::memory_order_relaxed);
}

float CrowdDistanceScale() { return CrowdDistance().load(std::memory_order_relaxed); }

void SetCrowdDistanceScale(float scale) {
  CrowdDistance().store(scale, std::memory_order_relaxed);
}

float GrassDistanceScale() { return GrassDistance().load(std::memory_order_relaxed); }

void SetGrassDistanceScale(float scale) {
  GrassDistance().store(scale, std::memory_order_relaxed);
}

bool GrassEnabled() { return Grass().load(std::memory_order_relaxed); }

void SetGrassEnabled(bool enabled) { Grass().store(enabled, std::memory_order_relaxed); }

float ShadowDistance() { return ShadowDistanceMeters().load(std::memory_order_relaxed); }

void SetShadowDistance(float meters) {
  ShadowDistanceMeters().store(meters, std::memory_order_relaxed);
}

ShadowFilter CurrentShadowFilter() {
  return ShadowFilter(ShadowFilterChoice().load(std::memory_order_relaxed));
}

void SetShadowFilter(ShadowFilter filter) {
  ShadowFilterChoice().store(uint32_t(filter), std::memory_order_relaxed);
}

void SetUpscalingAvailable(Upscaling kind) { g_upscaling_available |= 1u << uint32_t(kind); }

bool UpscalingAvailable(Upscaling kind) {
  return g_upscaling_available >> uint32_t(kind) & 1;
}

Upscaling CurrentUpscaling() {
  const Upscaling choice = Upscaling(UpscalingChoice().load(std::memory_order_relaxed));
  return UpscalingAvailable(choice) ? choice : Upscaling::kGame;
}

void SetUpscaling(Upscaling kind) {
  UpscalingChoice().store(uint32_t(kind), std::memory_order_relaxed);
}

bool UsesTemporalUpscaling() {
  const Upscaling kind = CurrentUpscaling();
  return kind == Upscaling::kFsr3 || kind == Upscaling::kDlss;
}

float Sharpening() {
  return float(SharpeningPercent().load(std::memory_order_relaxed)) / 100.0f;
}

void SetSharpeningPercent(int percent) {
  SharpeningPercent().store(percent, std::memory_order_relaxed);
}

}  // namespace moto::native

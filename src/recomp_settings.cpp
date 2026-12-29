// The port's own settings and their file. See recomp_settings.h.

#include "recomp_settings.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <string_view>
#include <system_error>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <rex/logging/log_category.h>

#include "aspect_ratio.h"
#include "hud_layout.h"
#include "native/graphics_settings.h"
#include "native/resolution.h"
#include "skip_intro.h"
#include "window_mode.h"

namespace moto {
namespace {

using namespace native;

constexpr const char* kGame = "Game (default)";
constexpr int kSliderLinks = 10;

constexpr SettingChoice kWindowModes[] = {
    {"Borderless (default)", int(WindowMode::kBorderless)},
    {"Windowed", int(WindowMode::kWindowed)},
    {"Fullscreen", int(WindowMode::kFullscreen)},
};
constexpr SettingChoice kAspectRatios[] = {
    {"Auto (default)", int(AspectRatio::kAuto)}, {"16:9 (Game)", int(AspectRatio::k16x9)},
    {"16:10", int(AspectRatio::k16x10)},         {"21:9", int(AspectRatio::k21x9)},
    {"32:9", int(AspectRatio::k32x9)},
};
// Percent of the game's.
constexpr SettingChoice kResolutions[] = {
    {"Auto (default)", kAutoPercent},
    {"0.5x", 50},
    {"0.67x", 67},
    {"0.75x", 75},
    {"1x (Game)", 100},
    {"1.25x", 125},
    {"1.5x", 150},
    {"2x", 200},
    {"3x", 300},
};
constexpr SettingChoice kHudLayouts[] = {{kGame, 0}, {"Fit to Screen", 1}};
constexpr SettingChoice kRenderers[] = {{"Native (default)", 1}, {"Emulated", 0}};
constexpr SettingChoice kFrameRates[] = {{kGame, 30}, {"60", 60}, {"120", 120}};
constexpr SettingChoice kAntiAliasing[] = {{kGame, int(AntiAliasing::kGame)},
                                           {"TAA", int(AntiAliasing::kTaa)},
                                           {"Off", int(AntiAliasing::kOff)}};
constexpr SettingChoice kUpscaling[] = {{kGame, int(Upscaling::kGame)},
                                        {"FSR 1", int(Upscaling::kFsr1)},
                                        {"FSR 3.1", int(Upscaling::kFsr3)},
                                        {"DLSS", int(Upscaling::kDlss)}};
constexpr SettingChoice kAnisotropic[] = {
    {kGame, 1}, {"2x", 2}, {"4x", 4}, {"8x", 8}, {"16x", 16}};
constexpr SettingChoice kOcclusion[] = {{kGame, int(AmbientOcclusion::kOff)},
                                        {"SSAO", int(AmbientOcclusion::kSsao)},
                                        {"HBAO+", int(AmbientOcclusion::kHbaoPlus)}};
constexpr SettingChoice kReflections[] = {{kGame, int(Reflections::kGame)},
                                          {"Quarter", int(Reflections::kQuarter)},
                                          {"Half", int(Reflections::kHalf)},
                                          {"Full", int(Reflections::kFull)}};
constexpr SettingChoice kShadowQualities[] = {{kGame, 1024}, {"2048", 2048}, {"4096", 4096}};
constexpr SettingChoice kShadowFilters[] = {{kGame, int(ShadowFilter::kGame)},
                                            {"Sharp", int(ShadowFilter::kSharp)},
                                            {"Soft", int(ShadowFilter::kSoft)},
                                            {"PCSS", int(ShadowFilter::kPcss)}};
constexpr SettingChoice kShadowDistances[] = {{kGame, 0}, {"250 m", 250}, {"400 m", 400}};
constexpr SettingChoice kDistances[] = {{kGame, 100}, {"1.5x", 150}, {"2x", 200}, {"3x", 300}};
constexpr SettingChoice kGameIsOn[] = {{"On (default)", 1}, {"Off", 0}};
constexpr SettingChoice kGameIsOff[] = {{"Off (default)", 0}, {"On", 1}};

int Percent(float times) { return int(times * 100.0f + 0.5f); }

// The real size of the picture: the resolution's description.
std::string PictureSize() {
  const ScreenFrame frame = CurrentScreenFrame();
  const float scale = RenderScale();
  return std::format("{}x{}", ScaledSize(frame.width, scale), ScaledSize(frame.height, scale));
}

// FSR 3.1 and DLSS smooth edges themselves, so they and Anti-Aliasing switch each other
// off. Without them the anti-aliasing from before is back.
void ChooseAntiAliasing(int value) {
  SetAntiAliasing(AntiAliasing(value));
  if (AntiAliasing(value) != AntiAliasing::kOff && UsesTemporalUpscaling()) {
    SetUpscaling(Upscaling::kGame);
  }
}

void ChooseUpscaling(int value) {
  static AntiAliasing before = AntiAliasing::kGame;
  const auto smooths = [](Upscaling kind) {
    return kind == Upscaling::kFsr3 || kind == Upscaling::kDlss;
  };
  const bool smoothed = smooths(CurrentUpscaling());
  SetUpscaling(Upscaling(value));
  if (smooths(Upscaling(value))) {
    if (CurrentAntiAliasing() != AntiAliasing::kOff) before = CurrentAntiAliasing();
    SetAntiAliasing(AntiAliasing::kOff);
  } else if (smoothed) {
    SetAntiAliasing(before);
  }
}

// The presets set every graphics setting at once. Window, aspect ratio, frame rate and HUD
// stay as they are.
enum Preset { kDefaultPreset, kPerformance, kHigh, kUltra, kCustom };
constexpr SettingChoice kPresets[] = {{"Default", kDefaultPreset},
                                      {"Performance", kPerformance},
                                      {"High", kHigh},
                                      {"Ultra", kUltra},
                                      {"Custom", kCustom}};
constexpr const char* kPresetDescriptions[] = {
    "The game's own look. Recommended for handhelds.",
    "A lower resolution, sharpened. For the Steam Deck and weaker PCs.",
    "Smoother edges, soft shading, reflections and longer draw distances. For mid-range PCs.",
    "Nearly everything at its best. For strong PCs.",
    "Your own mix. Left or right picks a preset again.",
};

// What each preset makes of a setting. They are set in this order: upscaling before
// anti-aliasing, as FSR 3.1 and DLSS bring the earlier anti-aliasing back when left.
struct PresetRow {
  const char* key;
  int values[kCustom];
};
constexpr int kTaa = int(AntiAliasing::kTaa), kSmaa = int(AntiAliasing::kGame);
constexpr PresetRow kPresetRows[] = {
    // Default, Performance, High, Ultra
    {"renderer", {1, 1, 1, 1}},
    {"resolution", {kAutoPercent, 75, kAutoPercent, kAutoPercent}},
    {"upscaling",
     {int(Upscaling::kGame), int(Upscaling::kFsr1), int(Upscaling::kGame),
      int(Upscaling::kGame)}},
    {"anti_aliasing", {kSmaa, kSmaa, kTaa, kTaa}},
    {"sharpening", {0, 90, 0, 0}},
    {"anisotropic_filtering", {1, 1, 8, 16}},
    {"ambient_occlusion",
     {int(AmbientOcclusion::kOff), int(AmbientOcclusion::kOff), int(AmbientOcclusion::kSsao),
      int(AmbientOcclusion::kHbaoPlus)}},
    {"ambient_occlusion_intensity", {100, 100, 100, 100}},
    {"reflections",
     {int(Reflections::kGame), int(Reflections::kGame), int(Reflections::kHalf),
      int(Reflections::kHalf)}},
    {"shadow_quality", {int(kGameShadowMapSize), int(kGameShadowMapSize), 2048, 4096}},
    {"shadow_filtering",
     {int(ShadowFilter::kGame), int(ShadowFilter::kGame), int(ShadowFilter::kGame),
      int(ShadowFilter::kPcss)}},
    {"shadow_distance", {0, 0, 0, 400}},
    {"prop_distance", {100, 100, 150, 200}},
    {"crowd_distance", {100, 100, 150, 200}},
    {"grass", {1, 1, 1, 1}},
    {"grass_distance", {100, 100, 150, 200}},
};

// Defined after the list of settings, which they read.
int CurrentPreset();
void ChoosePreset(int value);
std::string PresetDescription() { return kPresetDescriptions[CurrentPreset()]; }

constexpr auto kSlider = SettingKind::kSlider;
constexpr auto kChoice = SettingKind::kChoice;

const Setting kSettings[] = {
    {"preset", SettingGroup::kPreset, "Preset", nullptr, kChoice, kPresets, 0, kDefaultPreset,
     CurrentPreset, ChoosePreset, [](int value) { return value != kCustom; },
     PresetDescription, false},

    {"window", SettingGroup::kDisplay, "Window",
     "Borderless lets you switch to other programs without minimizing the game.", kChoice,
     kWindowModes, 0, int(WindowMode::kBorderless), [] { return int(CurrentWindowMode()); },
     [](int value) { SetWindowMode(WindowMode(value)); }},
    {"aspect_ratio", SettingGroup::kDisplay, "Aspect Ratio",
     "The shape of the picture. Auto follows your screen.", kChoice, kAspectRatios, 0,
     int(AspectRatio::kAuto), [] { return int(CurrentAspectRatio()); },
     [](int value) { SetAspectRatio(AspectRatio(value)); }},
    {"resolution", SettingGroup::kDisplay, "Resolution", nullptr, kChoice, kResolutions, 0,
     kAutoPercent, ResolutionPercent, SetResolutionPercent, nullptr, PictureSize},
    {"frame_rate", SettingGroup::kDisplay, "Frame Rate",
     "The game was made for 30. Higher rates run the whole game faster and smoother.", kChoice,
     kFrameRates, 0, int(kGameFrameRate), [] { return int(FrameRate()); },
     [](int value) { SetFrameRate(uint32_t(value)); }},

    {"renderer", SettingGroup::kAdvanced, "Renderer (Experimental)",
     "Not needed to play. Emulated copies the Xbox 360; most graphics settings need Native.", kChoice, kRenderers, 0,
     1, [] { return int(NativeRendering()); },
     [](int value) { SetNativeRendering(value != 0); }},
    {"anti_aliasing", SettingGroup::kImage, "Anti-Aliasing",
     "Smooths jagged edges. The game uses SMAA. Turns off FSR 3.1 and DLSS.", kChoice,
     kAntiAliasing, 0, int(AntiAliasing::kGame), [] { return int(CurrentAntiAliasing()); },
     ChooseAntiAliasing},
    {"upscaling", SettingGroup::kImage, "Upscaling",
     "Upscales the image to your screen. Set the resolution it scales from in Display, "
     "under Resolution.",
     kChoice, kUpscaling, 0, int(Upscaling::kGame), [] { return int(CurrentUpscaling()); },
     ChooseUpscaling,
     [](int value) { return UpscalingAvailable(Upscaling(value)); }},
    {"sharpening", SettingGroup::kImage, "Sharpening",
     "Makes details crisper. Works with every other setting.", kSlider, {}, 10, 0,
     [] { return Percent(Sharpening()); }, SetSharpeningPercent},
    {"anisotropic_filtering", SettingGroup::kImage, "Anisotropic Filtering",
     "Keeps the ground sharp in the distance.", kChoice, kAnisotropic, 0, 1,
     [] { return int(AnisotropicFiltering()); },
     [](int value) { SetAnisotropicFiltering(uint32_t(value)); }},

    {"ambient_occlusion", SettingGroup::kLighting, "Ambient Occlusion",
     "Darkens corners and the ground under objects.", kChoice, kOcclusion, 0,
     int(AmbientOcclusion::kOff), [] { return int(CurrentAmbientOcclusion()); },
     [](int value) { SetAmbientOcclusion(AmbientOcclusion(value)); }},
    {"ambient_occlusion_intensity", SettingGroup::kLighting, "Occlusion Intensity",
     "How dark ambient occlusion is. 100% is normal.", kSlider, {}, 20, 100,
     [] { return Percent(AmbientOcclusionIntensity()); }, SetAmbientOcclusionPercent},
    {"reflections", SettingGroup::kLighting, "Reflections",
     "Adds SSR to water, bikes and gear, at quarter, half or full resolution.", kChoice, kReflections, 0,
     0, [] { return int(ScreenReflections()); },
     [](int value) { SetScreenReflections(Reflections(value)); }},

    {"shadow_quality", SettingGroup::kShadows, "Shadow Quality",
     "Higher gives shadows cleaner edges. 4096 needs 350 MB of video memory.", kChoice,
     kShadowQualities, 0, int(kGameShadowMapSize), [] { return int(ShadowMapSize()); },
     [](int value) { SetShadowMapSize(uint32_t(value)); }},
    {"shadow_filtering", SettingGroup::kShadows, "Shadow Filtering",
     "How soft shadow edges are. PCSS softens with distance and costs the most.", kChoice,
     kShadowFilters, 0, int(ShadowFilter::kGame), [] { return int(CurrentShadowFilter()); },
     [](int value) { SetShadowFilter(ShadowFilter(value)); }},
    {"shadow_distance", SettingGroup::kShadows, "Shadow Distance",
     "How far away shadows are drawn. The game stops at about 180 m.", kChoice, kShadowDistances,
     0, 0, [] { return int(ShadowDistance()); },
     [](int value) { SetShadowDistance(float(value)); }},

    {"prop_distance", SettingGroup::kDrawDistance, "Prop Distance",
     "How far away trees, rocks and buildings are drawn in full.", kChoice, kDistances, 0, 100,
     [] { return Percent(PropDistanceScale()); },
     [](int value) { SetPropDistanceScale(float(value) / 100); }},
    {"crowd_distance", SettingGroup::kDrawDistance, "Crowd Distance",
     "How far away spectators are drawn.", kChoice, kDistances, 0, 100,
     [] { return Percent(CrowdDistanceScale()); },
     [](int value) { SetCrowdDistanceScale(float(value) / 100); }},
    {"grass", SettingGroup::kDrawDistance, "Grass", "Grass and small bushes. Off is faster.",
     kChoice, kGameIsOn, 0, 1, [] { return int(GrassEnabled()); },
     [](int value) { SetGrassEnabled(value != 0); }},
    {"grass_distance", SettingGroup::kDrawDistance, "Grass Distance",
     "How far away grass and small bushes are drawn.", kChoice, kDistances, 0, 100,
     [] { return Percent(GrassDistanceScale()); },
     [](int value) { SetGrassDistanceScale(float(value) / 100); }},

    {"hud_layout", SettingGroup::kHud, "HUD Layout",
     "Fit to Screen moves the HUD to the edges of screens that aren't 16:9.", kChoice,
     kHudLayouts, 0, 0, [] { return int(HudFitsScreen()); },
     [](int value) { SetHudFitsScreen(value != 0); }},
    {"hud_opacity", SettingGroup::kHud, "HUD Opacity",
     "Fades the HUD while riding. 0% hides it. Menus stay as they are.", kSlider, {}, 10, 100,
     HudOpacity, SetHudOpacity},
    {"start_vignette", SettingGroup::kHud, "Start Vignette",
     "The dark edges around the screen before an event starts.", kChoice, kGameIsOn, 0, 1,
     [] { return int(StartVignetteShown()); },
     [](int value) { SetStartVignetteShown(value != 0); }},

    {"skip_intro", SettingGroup::kAdvanced, "Skip Intro",
     "Goes straight to the start screen the next time you play.", kChoice, kGameIsOff, 0, 0,
     [] { return int(SkipIntro()); }, [](int value) { SetSkipIntro(value != 0); }},
};

const Setting* Find(std::string_view key) {
  const auto setting =
      std::ranges::find_if(kSettings, [&](const Setting& s) { return key == s.key; });
  return setting == std::end(kSettings) ? nullptr : setting;
}

// The preset that matches every setting it covers, or Custom.
int CurrentPreset() {
  for (int preset = kDefaultPreset; preset < kCustom; ++preset) {
    if (std::ranges::all_of(kPresetRows, [&](const PresetRow& row) {
          return Find(row.key)->get() == row.values[preset];
        })) {
      return preset;
    }
  }
  return kCustom;
}

void ChoosePreset(int value) {
  if (value >= kCustom) return;
  for (const PresetRow& row : kPresetRows) Find(row.key)->set(row.values[value]);
}

// Where the current value is in the list of choices; the first if it isn't in it.
size_t CurrentChoice(const Setting& setting) {
  const int value = setting.get();
  for (size_t i = 0; i < setting.choices.size(); ++i) {
    if (setting.choices[i].value == value) return i;
  }
  return 0;
}

bool IsValid(const Setting& setting, int value) {
  if (setting.kind == SettingKind::kSlider) {
    return value >= 0 && value <= kSliderLinks * setting.link_percent;
  }
  return std::ranges::any_of(setting.choices,
                             [&](const SettingChoice& choice) { return choice.value == value; });
}

std::filesystem::path FilePath() {
  wchar_t program[MAX_PATH];
  GetModuleFileNameW(nullptr, program, MAX_PATH);
  return std::filesystem::path(program).replace_filename("recomp_settings.ini");
}

}  // namespace

std::span<const Setting> AllSettings() { return kSettings; }

std::string SettingDescription(const Setting& setting) {
  return setting.describe ? setting.describe() : setting.description;
}

std::string SettingValueName(const Setting& setting) {
  if (setting.kind == SettingKind::kSlider) return std::format("{}%", setting.get());
  return setting.choices[CurrentChoice(setting)].name;
}

bool StepSetting(const Setting& setting, int direction) {
  const int before = setting.get();
  if (setting.kind == SettingKind::kSlider) {
    const int most = kSliderLinks * setting.link_percent;
    setting.set(std::clamp(before + direction * setting.link_percent, 0, most));
  } else {
    const size_t count = setting.choices.size();
    size_t next = CurrentChoice(setting);
    do next = (next + count + direction) % count;
    while (setting.available && !setting.available(setting.choices[next].value));
    setting.set(setting.choices[next].value);
  }
  return setting.get() != before;
}

void LoadSettings() {
  std::ifstream file(FilePath());
  std::string line;
  while (std::getline(file, line)) {
    const size_t equals = line.find('=');
    if (line.empty() || line[0] == ';' || equals == std::string::npos) continue;
    const std::string key = line.substr(0, line.find_last_not_of(' ', equals - 1) + 1);
    char* end = nullptr;
    const char* text = line.c_str() + equals + 1;
    const int value = int(std::strtol(text, &end, 10));
    const Setting* const setting = Find(key);
    if (!setting || !setting->saved || end == text || !IsValid(*setting, value)) {
      REXLOG_WARN("Recomp Settings: ignored \"{}\"", line);
      continue;
    }
    setting->set(value);
  }
  for (const Setting& setting : kSettings) {
    REXLOG_INFO("Recomp Settings: {} = {}", setting.key, setting.get());
  }
}

void SaveSettings() {
  static std::mutex saving;  // the menu and Alt+Enter are on different threads
  const std::lock_guard lock(saving);
  // Written next to the old file and then put in its place, so a crash halfway
  // can't lose the settings.
  const std::filesystem::path path = FilePath();
  std::filesystem::path unfinished = path;
  unfinished += ".new";
  {
    std::ofstream file(unfinished);
    file << "; Recomp Settings, saved by the game's menu.\n";
    for (const Setting& setting : kSettings) {
      if (setting.saved) file << setting.key << " = " << setting.get() << "\n";
    }
    file.flush();
    if (!file) {
      REXLOG_ERROR("Recomp Settings: couldn't save {}", unfinished.string());
      return;
    }
  }
  std::error_code error;
  std::filesystem::rename(unfinished, path, error);
  if (error) REXLOG_ERROR("Recomp Settings: couldn't save {}: {}", path.string(), error.message());
}

}  // namespace moto

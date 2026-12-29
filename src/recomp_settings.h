// The port's own settings, as one list: what each is called, what it can be, and how
// to read and change it. The Recomp Settings menu shows this list
// (recomp_settings_menu.cpp), and it is saved whenever something changes.
//
// The settings themselves live where they are used (graphics_settings.h, hud_layout.h,
// ...) and are read every frame, so a change shows at once.
//
// Saved in recomp_settings.ini next to the program.
#pragma once

#include <span>
#include <string>

namespace moto {

enum class SettingGroup { kNone, kPreset, kDisplay, kImage, kLighting, kShadows, kDrawDistance, kHud, kAdvanced };

// How a setting looks in the menu.
enum class SettingKind {
  kSlider,  // 10 chain links and a percentage
  kChoice,  // a name out of a list; also On and Off
};

struct SettingChoice {
  const char* name;
  int value;
};

struct Setting {
  const char* key;  // its name in the file
  SettingGroup group;
  const char* name;
  const char* description;  // unless it has describe
  SettingKind kind;
  std::span<const SettingChoice> choices;  // the default first; none for a slider
  int link_percent;                        // slider: what one chain link stands for
  int default_value;
  int (*get)();
  void (*set)(int value);
  bool (*available)(int value) = nullptr;  // null: every choice is
  std::string (*describe)() = nullptr;     // a description that changes
  bool saved = true;  // false: it follows from other settings and isn't in the file
};

std::span<const Setting> AllSettings();

// What the menu shows under the settings while this one is selected.
std::string SettingDescription(const Setting& setting);

// The current value in words: "80%", "FSR 3.1", ...
std::string SettingValueName(const Setting& setting);

// One step right (1) or left (-1). Sliders stop at their ends, choices go around.
// Returns whether it changed. Save afterwards.
bool StepSetting(const Setting& setting, int direction);

// Reads the file. Call once, before the game starts.
void LoadSettings();
void SaveSettings();

}  // namespace moto

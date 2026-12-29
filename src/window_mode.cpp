// How the game's window fills the screen. See window_mode.h.

#include "window_mode.h"

#include <atomic>

#include <rex/logging/log_category.h>
#include <rex/ui/ui_system.h>

namespace moto {
namespace {

// What ToggleWindowed goes back to.
std::atomic<WindowMode> g_mode_before_windowed{WindowMode::kBorderless};

void Set(rex::Setting<bool>& setting, bool value) {
  // As a change made while playing, so it wins over the options the game was started with.
  if (auto result = setting.Set(rex::SettingLayer::kRuntime, value); !result) {
    REXLOG_WARN("Window mode: {}", result.error().message);
  }
}

}  // namespace

WindowMode CurrentWindowMode() {
  rex::ui::IUISystem* ui = REX_UI();
  if (!ui) return WindowMode::kBorderless;
  const rex::ui::UISettings& settings = ui->GetSettings();
  if (!settings.fullscreen.Get()) return WindowMode::kWindowed;
  return settings.fullscreen_exclusive.Get() ? WindowMode::kFullscreen : WindowMode::kBorderless;
}

void SetWindowMode(WindowMode mode) {
  rex::ui::IUISystem* ui = REX_UI();
  if (!ui) return;
  rex::ui::UISettings& settings = ui->GetSettings();
  // The kind of fullscreen first, so the window doesn't pass through the other kind.
  if (mode != WindowMode::kWindowed) {
    Set(settings.fullscreen_exclusive, mode == WindowMode::kFullscreen);
  }
  Set(settings.fullscreen, mode != WindowMode::kWindowed);
}

void ToggleWindowed() {
  const WindowMode mode = CurrentWindowMode();
  if (mode == WindowMode::kWindowed) {
    SetWindowMode(g_mode_before_windowed);
  } else {
    g_mode_before_windowed = mode;
    SetWindowMode(WindowMode::kWindowed);
  }
}

}  // namespace moto

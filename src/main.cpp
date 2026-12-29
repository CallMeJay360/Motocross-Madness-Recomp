// motocross - ReXGlue Recompiled Project

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <vector>

#include <rex/app/title_app.h>
#include <rex/filesystem/file_system_factory.h>
#include <rex/kernel/runtime_settings.h>
#include <rex/kernel/title_exit.h>
#include <rex/kernel/title_runtime.h>
#include <rex/logging/log_category.h>
#include <rex/ui/ui_event.h>
#include <rex/ui/ui_system.h>
#include <rex/utility.h>

#include "generated/default/motocross_init.h"
#include "native/shader_cache.h"
#include "profiles.h"
#include "recomp_settings.h"
#include "window_mode.h"

namespace {

// The console's 512 MB had to hold everything. Here only textures, models and other memory the
// GPU reads share 512 MB; the rest (about 160 MB) has its own room. With the SDK's cap on the
// total, maps with far scenery came close to running out.
rex::Result<void> LiftMemoryCap(rex::kernel::TitleRuntime& title) {
  return title.GetRuntimeSettings().title_memory_mb.Set(rex::SettingLayer::kTitle, 0);
}

// Alt+Enter: windowed and back, saved like a change in the menu.
class WindowKeys : public rex::ui::IUIEventListener {
 public:
  void OnUIEvent(const rex::ui::UIEvent&) override {}

  void OnInputEvent(rex::InputEvent& event) override {
    if (event.type != rex::InputEvent::Type::kKeyDown || event.key != rex::VirtualKey::kReturn ||
        event.modifiers != rex::KeyModifiers::kAlt) {
      return;
    }
    event.handled = true;  // no Enter for the game
    if (event.repeat) return;
    moto::ToggleWindowed();
    moto::SaveSettings();
  }
};

}  // namespace

class MotocrossApp : public rex::app::TitleApp {
 public:
  MotocrossApp() : TitleApp("motocross", GetRecompiledModule()) {}

  ~MotocrossApp() override { moto::profiles::RestartIfAsked(); }

  // Where the rider's save folder is chosen. The app asks this during startup, once the
  // program's folder and the command line are known and the save folder can still be
  // changed; no other step of the SDK's falls in that window.
  rex::platform::CrashReporterOptions GetCrashOptions() override {
    moto::profiles::Start();
    return TitleApp::GetCrashOptions();
  }

  rex::Result<void> OnInit() override {
    if (auto lifted = LiftMemoryCap(GetTitleRuntime()); !lifted) {
      REXLOG_WARN("Memory cap: {}", lifted.error().message);
    }
    return TitleApp::OnInit();
  }

  rex::Result<void> OnTitleLaunch(rex::kernel::TitleRuntime& title) override {
    moto::LoadSettings();
    moto::native::StartShaderCache();
    if (auto* ui = REX_UI()) {
      window_keys_guard_.Reset();  // when the game restarts
      window_keys_guard_ = ui->AddEventListener(window_keys_);
    }
    return TitleApp::OnTitleLaunch(title);
  }

  // Exit Game closes the program, without the SDK's question whether to restart. A title
  // that stopped with an error still says so.
  void OnTitleExit(rex::kernel::TitleExitReason reason) override {
    using rex::kernel::TitleExitReason;
    if (reason == TitleExitReason::kNormalExit || reason == TitleExitReason::kHardExit) {
      rex::app::RequestShutdown(0);
      return;
    }
    TitleApp::OnTitleExit(reason);
  }

  void OnStop() override {
    window_keys_guard_.Reset();
    TitleApp::OnStop();
  }

 private:
  WindowKeys window_keys_;
  rex::ScopeGuard window_keys_guard_;
};

REX_TITLE_APP(MotocrossApp)

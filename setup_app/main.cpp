// Motocross Madness: the program players start. The first time it asks for the game file and
// the Xbox 360 system update and unpacks them next to itself; after that it starts the game.
//
//   <folder>/Motocross Madness.exe   this program (Linux: "Motocross Madness Setup")
//   <folder>/game/                   the game program, its settings and saves
//   <folder>/data/                   what was unpacked from the player's files
//
// The window can also put a newer release's zip over this one (update.h).
//
// --setup shows the window even when everything is set up. Built for Windows and Linux.

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

#include "install.h"
#include "steam.h"
#include "update.h"

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#endif

namespace fs = std::filesystem;

namespace {

constexpr const char* kName = "Motocross Madness";

std::string Utf8(const fs::path& path) {
  const auto text = path.u8string();
  return std::string(text.begin(), text.end());
}

fs::path FromUtf8(const std::string& text) {
  return fs::path(std::u8string(text.begin(), text.end()));
}

// Under Proton or Wine the window's Steam button can't work: closing Steam would close it.
bool UnderProton() {
#ifdef _WIN32
  HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  return ntdll && GetProcAddress(ntdll, "wine_get_version");
#else
  return false;
#endif
}

// RecompLauncher installs and updates the game itself, and says so in the environment.
bool UnderRecompLauncher() {
  const char* value = SDL_getenv("RECOMPLAUNCHER");
  return value && std::string_view(value) == "1";
}

struct App {
  fs::path root;
  SDL_Window* window = nullptr;

  std::mutex lock;  // guards what other threads set: the paths and the progress
  std::string game_file, update_folder;
  std::string release_zip;  // a newer release, to update with
  std::string step;
  std::string message;  // an error, or what the last button did
  float fraction = 0;
  std::atomic<bool> working{false};
  const char* work = "";  // the heading while working
  std::thread worker;
  bool ready = false;
  bool quit = false;
  bool ask_steam = false;  // the "close Steam" box is wanted
  bool record = false;     // the game logs its speed, a line a second

  fs::path GameExe() const { return root / "game" / "motocross.exe"; }

  // There while the performance log is wanted.
  fs::path RecordFile() const { return root / "data" / "record_performance"; }

  setup::SteamEntry Entry() const {
    setup::SteamEntry entry;
    entry.name = kName;
#ifdef _WIN32
    entry.exe = root / "Motocross Madness.exe";
#else
    entry.exe = root / "Motocross Madness.exe";  // the Windows program, run by Proton
    entry.use_proton = true;
#endif
    entry.folder = root;
    std::error_code ec;
    const fs::path icon = root / "data" / "assets" / "game_icon.png";
    if (fs::exists(icon, ec)) entry.icon = icon;
    return entry;
  }
};

bool LaunchGame(const App& app) {
  const std::string exe = Utf8(app.GameExe());
  const std::string folder = Utf8(app.root / "game");
  const std::string data = "--title.game_root=" + Utf8(app.root / "data" / "assets");
  // With the log on, the game writes a line a second to game/logs.
  std::error_code ec;
  const bool record = fs::exists(app.RecordFile(), ec);
  const char* args[] = {exe.c_str(), data.c_str(), "--ui.fullscreen=false",
                        "--ui.window_width=1280", "--ui.window_height=720",
                        record ? "--perf.gpu_timing=true" : nullptr, nullptr};
  SDL_PropertiesID props = SDL_CreateProperties();
  SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, (void*)args);
  SDL_SetStringProperty(props, SDL_PROP_PROCESS_CREATE_WORKING_DIRECTORY_STRING, folder.c_str());
  // The game writes its own logs. Handing it this program's standard handles can fail where
  // there are none to hand on, as when Steam starts it with Proton.
  SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_NULL);
  SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_NULL);
  SDL_Process* process = SDL_CreateProcessWithProperties(props);
  SDL_DestroyProperties(props);
  if (!process) return false;
  // Stay until the game ends: Steam takes the end of the program it started for the end of
  // the game.
  if (app.window) SDL_HideWindow(app.window);
  SDL_WaitProcess(process, true, nullptr);
  SDL_DestroyProcess(process);
  return true;
}

// Shows the folder with this program in it, and on Windows the program selected.
bool OpenFolder(const App& app) {
#ifdef _WIN32
  const std::wstring select = L"/select,\"" + (app.root / "Motocross Madness.exe").wstring() + L"\"";
  return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", L"explorer.exe", select.c_str(),
                                                 nullptr, SW_SHOWNORMAL)) > 32;
#else
  return SDL_OpenURL(("file://" + Utf8(app.root)).c_str());
#endif
}

void SDLCALL PickedGame(void* user, const char* const* files, int) {
  App& app = *static_cast<App*>(user);
  std::lock_guard guard(app.lock);
  if (files && files[0]) app.game_file = files[0];
}

void SDLCALL PickedUpdate(void* user, const char* const* files, int) {
  App& app = *static_cast<App*>(user);
  std::lock_guard guard(app.lock);
  if (files && files[0]) app.update_folder = files[0];
}

void SDLCALL PickedZip(void* user, const char* const* files, int) {
  App& app = *static_cast<App*>(user);
  std::lock_guard guard(app.lock);
  if (files && files[0]) app.release_zip = files[0];
}

void StartUpdate(App& app) {
  if (app.worker.joinable()) app.worker.join();
  app.working = true;
  app.work = "Updating...";
  app.fraction = 0;
  app.message.clear();
  app.worker = std::thread([&app, zip = FromUtf8(app.release_zip)] {
    std::string error;
    try {
      error = setup::Update(app.root, zip, [&app](float fraction, const std::string& step) {
        std::lock_guard guard(app.lock);
        app.fraction = fraction;
        app.step = step;
      });
    } catch (const std::exception&) {
      error = "A file could not be read or written.";
    }
    std::lock_guard guard(app.lock);
    app.message = error.empty() ? "Updated. Your saves and settings are as they were." : error;
    if (error.empty()) app.release_zip.clear();
    app.working = false;
  });
}

void Generate(App& app) {
  if (app.worker.joinable()) app.worker.join();
  app.work = "Setting up...";
  app.working = true;
  app.message.clear();
  app.worker = std::thread([&app, game = FromUtf8(app.game_file),
                            update = FromUtf8(app.update_folder)] {
    std::string error;
    try {
      error = setup::Install(app.root, game, update, [&app](float fraction, const std::string& step) {
        std::lock_guard guard(app.lock);
        app.fraction = fraction;
        app.step = step;
      });
    } catch (const std::exception&) {
      error = "A file could not be read or written.";
    }
    std::lock_guard guard(app.lock);
    app.message = error;
    app.ready = error.empty();
    app.working = false;
  });
}

// One "label, path, Browse" row. Returns true when Browse was pressed.
bool PathRow(const char* label, const std::string& path, float scale) {
  ImGui::TextUnformatted(label);
  const float button = 96 * scale;
  std::string shown = path.empty() ? "none selected" : path;
  ImGui::PushID(label);
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - button - ImGui::GetStyle().ItemSpacing.x);
  ImGui::InputText("##path", shown.data(), shown.size() + 1, ImGuiInputTextFlags_ReadOnly);
  ImGui::SameLine();
  const bool pressed = ImGui::Button("Browse", ImVec2(button, 0));
  ImGui::PopID();
  ImGui::Spacing();
  return pressed;
}

bool BigButton(const char* label, float scale) {
  const ImVec2 size(260 * scale, 52 * scale);
  ImGui::SetCursorPosX((ImGui::GetWindowWidth() - size.x) / 2);
  return ImGui::Button(label, size);
}

void Draw(App& app, float scale) {
  const ImGuiViewport* view = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(view->WorkPos);
  ImGui::SetNextWindowSize(view->WorkSize);
  ImGui::Begin("##main", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
  std::lock_guard guard(app.lock);

  if (app.working) {
    ImGui::TextUnformatted(app.work);
    ImGui::Spacing();
    ImGui::ProgressBar(app.fraction, ImVec2(-1, 28 * scale));
    ImGui::Spacing();
    ImGui::TextUnformatted(app.step.c_str());
  } else if (!app.ready) {
    if (PathRow("Game file", app.game_file, scale)) {
      SDL_ShowOpenFileDialog(PickedGame, &app, app.window, nullptr, 0, nullptr, false);
    }
    if (PathRow("Xbox 360 system update folder", app.update_folder, scale)) {
      SDL_ShowOpenFolderDialog(PickedUpdate, &app, app.window, nullptr, false);
    }
    ImGui::Spacing();
    ImGui::BeginDisabled(app.game_file.empty() || app.update_folder.empty());
    if (BigButton("GENERATE", scale)) {
      Generate(app);
    }
    ImGui::EndDisabled();
  } else {
    ImGui::TextUnformatted("Ready to play");
    ImGui::Spacing();
#ifdef _WIN32
    if (BigButton("PLAY", scale)) {
      if (LaunchGame(app)) {
        app.quit = true;
      } else {
        app.message = std::string("The game could not be started: ") + SDL_GetError();
      }
    }
#else
    // On Linux the game runs through Steam, which runs it with Proton.
    if (BigButton("PLAY IN STEAM", scale) && !SDL_OpenURL(setup::SteamRunUrl(app.Entry()).c_str())) {
      app.message = "Steam could not be started.";
    }
#endif
    ImGui::Spacing();
    if (ImGui::Checkbox("Record a performance log", &app.record)) {
      std::error_code ec;
      if (app.record) {
        std::ofstream(app.RecordFile()) << "1\n";
      } else {
        fs::remove(app.RecordFile(), ec);
      }
    }
    if (app.record) {
      ImGui::TextWrapped("Ride for a few minutes, then send the newest file in game/logs "
                         "and game/recomp_settings.ini.");
    }
    ImGui::Spacing();
    if (ImGui::Button("Change files")) {
      app.ready = false;
      app.message.clear();
    }
    ImGui::SameLine();
    if (ImGui::Button("Open game folder") && !OpenFolder(app)) {
      app.message = "The folder could not be opened.";
    }
    if (!UnderProton()) {
      const float width = 140 * scale;
      ImGui::SameLine(ImGui::GetWindowWidth() - width - ImGui::GetStyle().WindowPadding.x);
      if (ImGui::Button("Add to Steam", ImVec2(width, 0))) app.ask_steam = true;
    }
    if (!UnderRecompLauncher()) {
      ImGui::Spacing();
      ImGui::Separator();
      ImGui::Spacing();
      if (PathRow("Update: the new release's zip (or drop it on this window)", app.release_zip,
                  scale)) {
        static constexpr SDL_DialogFileFilter kZip = {"Zip", "zip"};
        SDL_ShowOpenFileDialog(PickedZip, &app, app.window, &kZip, 1, nullptr, false);
      }
      ImGui::BeginDisabled(app.release_zip.empty());
      if (ImGui::Button("Start update")) StartUpdate(app);
      ImGui::EndDisabled();
    }
  }

  if (!app.message.empty()) {
    ImGui::Spacing();
    ImGui::TextWrapped("%s", app.message.c_str());
  }

  if (app.ask_steam) {
    ImGui::OpenPopup("Add to Steam##box");
    app.ask_steam = false;
  }
  ImGui::SetNextWindowSize(ImVec2(440 * scale, 0));
  if (ImGui::BeginPopupModal("Add to Steam##box", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    const bool running = setup::SteamIsRunning();
    ImGui::TextWrapped(running ? "Please close Steam first (Steam menu, Exit)."
                               : "Steam is closed. Add the game to your library now?");
    ImGui::Spacing();
    ImGui::BeginDisabled(running);
    if (ImGui::Button("Add it", ImVec2(120 * scale, 0))) {
      const fs::path steam = setup::SteamFolder();
      const std::string error = steam.empty() ? "Steam was not found on this computer."
                                              : setup::AddToSteam(steam, app.Entry());
      app.message = error.empty() ? "Added. Open Steam to find the game in your library." : error;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(120 * scale, 0))) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }
  ImGui::End();
}

void LoadFont(float scale) {
  std::error_code ec;
  for (const char* file : {"C:/Windows/Fonts/segoeui.ttf",
                           "/usr/share/fonts/noto/NotoSans-Regular.ttf",
                           "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                           "/usr/share/fonts/TTF/DejaVuSans.ttf"}) {
    if (fs::exists(file, ec) && ImGui::GetIO().Fonts->AddFontFromFileTTF(file, 18 * scale)) return;
  }
  ImFontConfig config;
  config.SizePixels = 16 * scale;
  ImGui::GetIO().Fonts->AddFontDefault(&config);
}

// The setup without a window, for RecompLauncher (recomplauncher.json in the release):
//   --prepare --game=<game file> --system-update=<folder>
// It prints "progress <0 to 1> <what>" lines, and "wrong-input <id> <why>" for a file that
// won't do. Once set up it does nothing, also without the two files.
int Prepare(const fs::path& root, int argc, char** argv) {
  const auto say = [](const std::string& line) {
    std::fputs((line + "\n").c_str(), stdout);
    std::fflush(stdout);
  };
  const auto argument = [&](std::string_view name) {
    for (int i = 1; i < argc; ++i) {
      const std::string_view text = argv[i];
      if (text.starts_with(name)) return std::string(text.substr(name.size()));
    }
    return std::string();
  };
  if (setup::IsInstalled(root)) {
    say("progress 1 Already built");
    return 0;
  }
  const std::string game = argument("--game=");
  const std::string update = argument("--system-update=");
  if (game.empty()) {
    say("wrong-input game Choose your Motocross Madness game file.");
    return 1;
  }
  if (update.empty() || setup::FindUpdateFolder(FromUtf8(update)).empty()) {
    say("wrong-input system_update Choose the folder with your unpacked Xbox 360 system update.");
    return 1;
  }
  std::string error;
  try {
    int last = -1;
    error = setup::Install(root, FromUtf8(game), FromUtf8(update),
                           [&](float fraction, const std::string& step) {
                             const int percent = int(fraction * 100);
                             if (percent == last) return;
                             last = percent;
                             char number[16];
                             std::snprintf(number, sizeof number, "%.2f", fraction);
                             say("progress " + std::string(number) + " " + step);
                           });
  } catch (const std::exception&) {
    error = "A file could not be read or written.";
  }
  if (error.empty()) return 0;
  const bool game_file = error.starts_with("That file") || error.starts_with("That is not") ||
                         error.starts_with("Unpacking the game");
  say((game_file ? "wrong-input game " : "") + error);
  return 1;
}

}  // namespace

int main(int argc, char** argv) {
  App app;
  const char* base = SDL_GetBasePath();
  if (!base) return 1;
  app.root = FromUtf8(base);
  if (!app.root.has_filename()) app.root = app.root.parent_path();  // drop the trailing slash
  for (int i = 1; i < argc; ++i) {
    if (std::string_view(argv[i]) == "--prepare") return Prepare(app.root, argc, argv);
  }
  app.ready = setup::IsInstalled(app.root);
  std::error_code ec;
  app.record = fs::exists(app.RecordFile(), ec);

  bool show = false;
  for (int i = 1; i < argc; ++i) show |= std::string(argv[i]) == "--setup";
#ifdef _WIN32
  if (app.ready && !show && LaunchGame(app)) return 0;
#endif

  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) return 1;
  float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
  if (scale <= 0) scale = 1;
  app.window = SDL_CreateWindow(kName, int(620 * scale), int(500 * scale),
                                SDL_WINDOW_HIGH_PIXEL_DENSITY);
  SDL_Renderer* renderer = app.window ? SDL_CreateRenderer(app.window, nullptr) : nullptr;
  if (!renderer) return 1;
  SDL_SetRenderVSync(renderer, 1);

  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard;
  ImGui::StyleColorsDark();
  ImGuiStyle& style = ImGui::GetStyle();
  style.WindowPadding = ImVec2(20, 18);
  style.FramePadding = ImVec2(10, 7);
  style.ItemSpacing = ImVec2(10, 8);
  style.FrameRounding = 4;
  style.ScaleAllSizes(scale);
  LoadFont(scale);
  ImGui_ImplSDL3_InitForSDLRenderer(app.window, renderer);
  ImGui_ImplSDLRenderer3_Init(renderer);

  while (!app.quit) {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
      ImGui_ImplSDL3_ProcessEvent(&event);
      if (event.type == SDL_EVENT_QUIT) app.quit = !app.working;
      if (event.type == SDL_EVENT_DROP_FILE && event.drop.data &&
          std::string_view(event.drop.data).ends_with(".zip")) {
        std::lock_guard guard(app.lock);
        app.release_zip = event.drop.data;
      }
    }
    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    Draw(app, scale);
    ImGui::Render();
    SDL_SetRenderScale(renderer, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
    SDL_SetRenderDrawColor(renderer, 20, 20, 22, 255);
    SDL_RenderClear(renderer);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
    SDL_RenderPresent(renderer);
    SDL_Delay(8);
  }

  if (app.worker.joinable()) app.worker.join();
  ImGui_ImplSDLRenderer3_Shutdown();
  ImGui_ImplSDL3_Shutdown();
  ImGui::DestroyContext();
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(app.window);
  SDL_Quit();
  return 0;
}

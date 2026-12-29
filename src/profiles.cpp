#include "profiles.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <fstream>
#include <string>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#include <rex/app/title_app.h>
#include <rex/logging/log_category.h>
#include <rex/path_settings.h>
#include <rex/setting.h>

namespace moto::profiles {
namespace {

namespace fs = std::filesystem;

// What the SDK calls its one built-in profile, and the game, in the save folder.
constexpr const char* kSavesFolder = "B13EBABEBABEBABE";
constexpr const char* kAchievementsFile = "achievements/58410B0F.toml";

fs::path g_base;  // Rider 1's folder, with the list
std::vector<int> g_riders;
int g_active = 0;
// A rider whose save is to be moved away at the next start, and one who was deleted.
int g_reset = 0;
int g_deleted = 0;
bool g_restart = false;
// The restart follows a choice of rider, so the next start doesn't ask again.
bool g_chosen = false;
bool g_ask = true;

fs::path FolderOf(int rider) {
  return rider <= 1 ? g_base : g_base / "profiles" / std::format("rider{}", rider);
}

void Write() {
  std::error_code ec;
  fs::create_directories(g_base, ec);
  const fs::path path = g_base / "profiles.ini";
  fs::path unfinished = path;
  unfinished += ".new";
  {
    std::ofstream file(unfinished);
    file << "riders=";
    for (const int rider : g_riders) file << rider << ',';
    file << "\nactive=" << g_active << "\nreset=" << g_reset << "\ndeleted=" << g_deleted
         << "\nchosen=" << g_chosen << '\n';
  }
  fs::rename(unfinished, path, ec);
  if (ec) REXLOG_WARN("Profiles: couldn't save the list: {}", ec.message());
}

// False without a list.
bool Read() {
  std::ifstream file(g_base / "profiles.ini");
  if (!file) return false;
  std::string line;
  while (std::getline(file, line)) {
    const size_t equals = line.find('=');
    if (equals == std::string::npos) continue;
    const std::string key = line.substr(0, equals);
    const char* value = line.c_str() + equals + 1;
    if (key == "active") g_active = std::atoi(value);
    if (key == "reset") g_reset = std::atoi(value);
    if (key == "deleted") g_deleted = std::atoi(value);
    if (key == "chosen") g_chosen = std::atoi(value) != 0;
    if (key != "riders") continue;
    while (*value) {
      char* end = nullptr;
      const long rider = std::strtol(value, &end, 10);
      if (end == value) break;
      if (rider > 0) g_riders.push_back(static_cast<int>(rider));
      value = *end == ',' ? end + 1 : end;
    }
  }
  return true;
}

// Moves a rider's save and achievements (and, for a deleted rider, avatar) out of the way.
void MoveAway(int rider, bool avatar_too) {
  const auto time = std::chrono::duration_cast<std::chrono::seconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count();
  const fs::path to = g_base / "deleted" / std::format("rider{}-{}", rider, time);
  const fs::path from = FolderOf(rider);
  std::vector<fs::path> parts = {kSavesFolder, kAchievementsFile};
  if (avatar_too) parts.emplace_back("avatar.bin");
  for (const fs::path& part : parts) {
    std::error_code ec;
    if (!fs::exists(from / part, ec)) continue;
    fs::create_directories((to / part).parent_path(), ec);
    fs::rename(from / part, to / part, ec);
    if (ec) REXLOG_WARN("Profiles: couldn't move {}: {}", (from / part).string(), ec.message());
  }
}

void Restart() {
  Write();
  g_restart = true;
  rex::app::RequestShutdown(0);
}

int FreeNumber() {
  int rider = 1;
  while (std::ranges::find(g_riders, rider) != g_riders.end()) ++rider;
  return rider;
}

}  // namespace

void Start() {
  static bool started = false;
  if (started) return;
  started = true;
  auto& paths = REX_PATHS();
  g_base = paths.user_root.Get();
  if (g_base.empty()) return;
  if (!Read()) {
    // A save from before there were profiles is Rider 1's.
    std::error_code ec;
    if (fs::exists(g_base / kSavesFolder, ec)) {
      g_riders = {1};
      g_active = 1;
      Write();
    }
  }
  if (g_reset || g_deleted) {
    if (g_reset) MoveAway(g_reset, false);
    if (g_deleted) MoveAway(g_deleted, true);
    g_reset = g_deleted = 0;
    Write();
  }
  if (g_chosen) {
    g_ask = false;
    g_chosen = false;
    Write();
  }
  if (g_active <= 1) return;
  // The caches stay where they are, for all riders.
  const fs::path cache = paths.cache_root.Get();
  const auto user = paths.user_root.Set(rex::SettingLayer::kRuntime, FolderOf(g_active));
  const auto kept = paths.cache_root.Set(rex::SettingLayer::kRuntime, cache);
  if (!user || !kept) REXLOG_WARN("Profiles: couldn't use the folder of Rider {}", g_active);
}

const std::vector<int>& Riders() { return g_riders; }
int Active() { return g_active; }

bool AskAtStart() { return g_ask; }

void CreateFirst() {
  if (!g_riders.empty()) return;
  g_riders = {1};
  g_active = 1;
  Write();
}

void AddAndSwitch() {
  const int rider = FreeNumber();
  g_riders.push_back(rider);
  std::ranges::sort(g_riders);
  std::error_code ec;
  fs::create_directories(FolderOf(rider), ec);
  SwitchTo(rider);
}

void SwitchTo(int rider) {
  g_active = rider;
  g_chosen = true;
  Restart();
}

void Reset(int rider) {
  g_reset = rider;
  g_chosen = true;
  Restart();
}

void Delete(int rider) {
  std::erase(g_riders, rider);
  if (rider != g_active) {
    MoveAway(rider, true);
    Write();
    return;
  }
  // Its files are in use until the game has closed; Start moves them.
  g_deleted = rider;
  g_active = g_riders.empty() ? 0 : g_riders.front();
  Restart();
}

fs::path AvatarFile() { return FolderOf(g_active) / "avatar.bin"; }

void RestartIfAsked() {
  if (!g_restart) return;
#ifdef _WIN32
  STARTUPINFOW startup{.cb = sizeof(startup)};
  PROCESS_INFORMATION process{};
  std::wstring command = GetCommandLineW();
  if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                     &startup, &process)) {
    // Or the new window can open behind other programs, as if the game had just closed.
    AllowSetForegroundWindow(process.dwProcessId);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
  }
#else
  std::ifstream file("/proc/self/cmdline", std::ios::binary);
  std::vector<std::string> arguments;
  for (std::string argument; std::getline(file, argument, '\0');) arguments.push_back(argument);
  std::vector<char*> pointers;
  for (std::string& argument : arguments) pointers.push_back(argument.data());
  pointers.push_back(nullptr);
  if (!arguments.empty()) execv("/proc/self/exe", pointers.data());
#endif
}

}  // namespace moto::profiles

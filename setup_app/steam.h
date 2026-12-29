// "Add to Steam": adds the game as a non-Steam game, and on Linux also chooses Proton for
// it. Steam must be closed, as it writes these files itself when it exits. Each changed file
// is first copied to <name>.motocross-backup.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace setup {

struct SteamEntry {
  std::string name;
  std::filesystem::path exe;
  std::filesystem::path folder;  // the program starts here
  std::filesystem::path icon;    // may be empty
  bool use_proton = false;       // Linux: run this Windows program with Proton
};

bool SteamIsRunning();
std::filesystem::path SteamFolder();  // empty if Steam isn't found

// The shortcut's number in Steam, from its exe and name.
uint32_t ShortcutId(const SteamEntry& entry);
// The link that starts the shortcut.
std::string SteamRunUrl(const SteamEntry& entry);

// Empty on success, otherwise a message for the player.
std::string AddToSteam(const std::filesystem::path& steam, const SteamEntry& entry);

// The file formats, on their own for testing. false: the file is not understood.
bool AddShortcut(std::string& shortcuts_vdf, const SteamEntry& entry);
bool SetCompatTool(std::string& config_vdf, uint32_t shortcut_id, const std::string& tool);

}  // namespace setup

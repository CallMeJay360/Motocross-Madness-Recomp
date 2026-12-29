// Unpacks the player's two files into the folder the game reads.
//   data/assets        the game, from its download package
//   data/avatar/pack   avatar parts, from system update package FFFE07DF00000002
//   data/avatar/defaults  the default avatar, from FFFE07DF00000006
#pragma once

#include <filesystem>
#include <functional>
#include <string>

namespace setup {

// fraction 0..1, and what is being done in plain words.
using Progress = std::function<void(float, const std::string&)>;

bool IsInstalled(const std::filesystem::path& root);

// The folder holding FFFE07DF00000002 and 6: `picked` itself or one below it, whatever its
// name. Empty if none; `missing` then names what was not found.
std::filesystem::path FindUpdateFolder(const std::filesystem::path& picked,
                                       std::string* missing = nullptr);

// Empty on success, otherwise a message for the player.
std::string Install(const std::filesystem::path& root, const std::filesystem::path& game_file,
                    const std::filesystem::path& update_folder, const Progress& progress);

}  // namespace setup

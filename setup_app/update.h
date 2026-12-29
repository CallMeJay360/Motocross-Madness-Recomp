// Puts a newer release, still zipped, over this install, so players don't have to unzip and
// copy it themselves. Only the program's files are replaced: the zip holds no saves,
// settings or unpacked game files. What gets replaced is moved to previous_version/.
#pragma once

#include <filesystem>
#include <string>

#include "install.h"

namespace setup {

// Empty on success, otherwise a message for the player. Nothing is changed unless the
// whole zip could be read.
std::string Update(const std::filesystem::path& root, const std::filesystem::path& zip,
                   const Progress& progress);

}  // namespace setup

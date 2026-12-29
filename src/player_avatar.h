// Player 1's avatar, the rider: where it comes from and where changes to it go.
#pragma once

#include <array>
#include <cstdint>

#include "avatar/xam_avatar_assets.h"

namespace moto {

using AvatarManifest = std::array<uint8_t, xe::kernel::xam::avatar::kManifestSize>;

// False without the console's avatar parts.
bool PlayerAvatar(AvatarManifest& manifest);
// Gives the game this avatar from now on, without saving it.
void PreviewPlayerAvatar(const AvatarManifest& manifest);
// Saves it for the playing rider, and gives it to the game.
void SavePlayerAvatar(const AvatarManifest& manifest);

}  // namespace moto

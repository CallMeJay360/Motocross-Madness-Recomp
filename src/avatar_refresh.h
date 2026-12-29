// Rebuilds the player's rider while the game runs, so a change to the avatar shows at once.
#pragma once

#include "game_flash.h"

namespace moto {

void RefreshRider(flash::GameCalls& game);

}  // namespace moto

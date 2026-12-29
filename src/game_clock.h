// The game's own clock. Each update covers as much time as really passed, in steps of 8.32 ms:
// usually four, and more after an update that took too long.
#pragma once

namespace moto {

// How much time the update covers that the game draws now, in milliseconds. That's the one
// before the newest: things move by an update's time only in the frame after it. 0 at first.
float DrawnUpdateTime();

}  // namespace moto

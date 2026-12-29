// Native renderer: has the game draw all of the nearby ground's textures again.

#pragma once

namespace moto::native {

// For a switch to the emulated renderer, which leaves the ground out while native draws it
// (see ground_redraw.cpp). Any thread.
void RedrawGround();

}  // namespace moto::native

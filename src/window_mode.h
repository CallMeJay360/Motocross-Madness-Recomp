// How the game's window fills the screen. The SDK's window does the work; this turns
// its two switches (fullscreen, and whether that is exclusive) into one choice.
#pragma once

namespace moto {

enum class WindowMode {
  kFullscreen,  // the screen belongs to the game, which minimizes when you switch away
  kBorderless,  // a window without edges over the whole screen
  kWindowed,
};

// Any thread. A change shows at once.
WindowMode CurrentWindowMode();
void SetWindowMode(WindowMode mode);

// From fullscreen or borderless to windowed, and back to the one it was.
void ToggleWindowed();

}  // namespace moto

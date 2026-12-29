// HUD layout for screens that aren't 16:9, and HUD opacity.
//
//   16:9           the HUD and menus keep to a centered 16:9 area
//   Fit to Screen  the race HUD's parts move out to the screen's edges at
//                  their own shape; parts in the middle stay there. Menus with
//                  a narrow panel at the left move to the left edge, wide pages
//                  stay centered, and the player's stats go to the right
//
// The HUD is made of Flash clips with names, such as
// _level0.INFO.EVENT_HUD.TIME_ANIM. While a clip draws, HudOffset() tells the
// native 2D pass's capture how far to move it. Native HUD only.
//
// Opacity fades the HUD shown while playing, not the menus. Native HUD only,
// except 0% (off), which works in both.

#pragma once

#include <string>

namespace moto {

// Any thread. Starts at 16:9.
bool HudFitsScreen();
void SetHudFitsScreen(bool fits);

// How far the clip being drawn on this thread moves, in margins between the
// centered 16:9 area and the screen's edges: -1 left or up, 1 right or down.
struct HudOffset {
  float x = 0.0f;
  float y = 0.0f;
};
HudOffset CurrentHudOffset();

// Whether the clip being drawn on this thread covers the whole screen, in both
// layouts: it is stretched to the screen's shape instead of moved.
bool CurrentHudClipFillsScreen();

// HUD opacity in percent, 100 to 0 (off). Any thread. Starts at 100.
int HudOpacity();
void SetHudOpacity(int percent);

// The dark edges around the screen before an event starts ("Press A"). Any thread.
// Shown, as in the game.
bool StartVignetteShown();
void SetStartVignetteShown(bool shown);

// The opacity of the clip being drawn on this thread, 0 to 1; 1 in menus.
float CurrentHudClipOpacity();

}  // namespace moto

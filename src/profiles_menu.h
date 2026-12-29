// The Profiles pages: the riders, switching, adding, resetting and deleting them, and
// Customize Avatar, and the list of achievements. Opened from the main menu (main_menu.cpp) and shown on the Help &
// Options screen, whose hooks (recomp_settings_menu.cpp) pass what happens on to here.
#pragma once

#include "game_flash.h"

namespace moto::profiles_menu {

// The screen is to open on these pages: from the main menu's entry, or (at_start) to
// ask who is playing, where choosing a rider goes on to the main menu.
void Want(bool at_start);
bool IsWanted();
// The same, for the list of achievements.
void WantAchievements();

void Open(flash::GameCalls& game, rex::u32 screen);
bool IsOpen(rex::u32 screen);
void Close();
// Whether the last choice ends the pages, to go back to the main menu.
bool IsDone();
// Whether B leaves the screen from here.
bool AtTop();

void Choose(flash::GameCalls& game, rex::u32 screen, rex::u32 row);
void Step(flash::GameCalls& game, rex::u32 screen, int direction);
void Reset(flash::GameCalls& game, rex::u32 screen);
void Back(flash::GameCalls& game, rex::u32 screen);
// The selection moved. A page too long for the screen scrolls.
void Moved(flash::GameCalls& game, rex::u32 screen);
// Whether the page's button prompts are its own, and shows them.
bool HasOwnPrompts(rex::u32 screen);
void ShowPrompts(flash::GameCalls& game, rex::u32 screen);
// Puts the selected row's description under the rows.
void Describe(flash::GameCalls& game, rex::u32 screen);

}  // namespace moto::profiles_menu

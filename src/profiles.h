// The riders (profiles): who there is, who is playing, and where each one's save is.
//
// Every rider has a folder of their own for saves, achievements and avatar, which the
// game is pointed at as it starts. Rider 1's is the port's usual save folder, so a save
// made before profiles existed is Rider 1's. The others are in profiles/rider<N> in it.
// The list is in profiles.ini there.
//
// The game reads its save once, so whatever changes the riders' own save closes the
// game and starts it again. Nothing is erased: reset and deleted saves are moved to
// the "deleted" folder.
#pragma once

#include <filesystem>
#include <vector>

namespace moto::profiles {

// Reads the list, does what was left to do and points the game at the rider's folder.
// Call once, while the save folder can still be changed.
void Start();

const std::vector<int>& Riders();  // empty until the first one is made
int Active();                      // 0: none

// Whether to ask who is playing: at every start, except one that follows a choice.
bool AskAtStart();

// Makes Rider 1, for a first start. The game is already using that folder.
void CreateFirst();

// These restart the game.
void AddAndSwitch();
void SwitchTo(int rider);
void Reset(int rider);
// Deleting another rider than the one playing needs no restart.
void Delete(int rider);

// The file with the playing rider's avatar. It need not exist yet.
std::filesystem::path AvatarFile();

// After the game has closed: starts it again if one of the above asked for that.
void RestartIfAsked();

}  // namespace moto::profiles

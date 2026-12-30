# Motocross Madness (unofficial PC port)

An unofficial, free fan project. **It is not affiliated with, endorsed by or supported by
Microsoft, Microsoft Studios, Hello There Games or any other owner of the game.** Motocross
Madness and Xbox 360 are the property of their owners.

No game files are included. You need your own.

## What you need

- Your own copy of Motocross Madness (Xbox 360, XBLA): the downloaded game file.
- An Xbox 360 system update, unpacked on your PC (tested: 2.0.13604.0 and 17559). With
  17559 your rider is made up at random once, as it has no stock rider. The setup looks
  for the files `FFFE07DF00000002` and `FFFE07DF00000006` in the folder you pick.
- Windows 10 or 11 (64-bit) with a DirectX 12 graphics card, or SteamOS / Linux with Proton.
- About 2 GB of free space.

## Windows

1. Unzip the folder somewhere you can write to (not Program Files).
2. Run **Motocross Madness.exe**.
3. Pick your game file and your system update folder, then press **GENERATE**.
4. Press **PLAY**. From then on the program starts the game straight away.

**Open game folder** shows where the program is, to start it from there next time.

**Add to Steam** (on the Ready to play screen) adds it as a non-Steam game. Close Steam first.

## Steam Deck and Linux

1. In Desktop Mode, unzip the folder.
2. Run **Motocross Madness Setup** (right-click, Properties, allow it to run, if asked).
3. Pick your two files and press **GENERATE**.
4. Close Steam, press **Add to Steam**, open Steam again and start the game there.

## Updating

Don't unzip a new release over your folder. Run **Set Up Launcher.bat** (Linux: **Motocross
Madness Setup**), pick the new zip under **Update** (or drop it on the window) and press **Start
update**. Your saves, profiles, settings and unpacked game files stay; the replaced program
files are kept in `previous_version`.

## RecompLauncher

The game can also be installed with [RecompLauncher](https://recomplauncher.com): it asks for your
game file and system update folder, sets the game up, and installs new releases itself.

## Profiles and your rider

The game asks who is playing when it starts. **Profiles and Avatar** on the main menu keeps several riders apart, each with their own save and avatar.
Choose your own rider there to **Customize Avatar**, reset progress or delete it.

## Achievements

**Achievements** on the main menu lists them all; the ones you have are lit, the rest dimmed.
Each rider has their own.

## Options and performance log

To open the launcher's window again, run **Set Up Launcher.bat** (in Steam: add `--setup` to the launch
options). Tick **Record a performance log**, ride for a few minutes, then send the newest
file in `game/logs` together with `game/recomp_settings.ini`.

## Good to know

- Graphics: Help & Options > Recomp Settings > Preset. Default suits handhelds (aim for 60 FPS at most there, not 120); Performance is
  lighter still.
- Frame rate: in the game, Help & Options > Recomp Settings > Display > Frame Rate. 30 is the
  original; 60 and 120 are real frames, so your machine has to keep up.
- The setup does not prepare graphics shaders ahead, so the first races can stutter while they
  are made. They are kept after that.
- `Your Avatar/avatar.bin` is Rider 1's avatar; see the text file next to it.
- Above 30 frames a second, waterfalls in Australia may flicker now and then.
- Saves are in `game/user`. Keep that folder when you update.
- FSR works on all cards. **DLSS** (NVIDIA RTX cards only) is not included. To add it, download
  `nvngx_dlss.dll` from https://github.com/NVIDIA/DLSS (folder `lib/Windows_x86_64/rel`), put it
  in the `game` folder next to `motocross.exe` and start the game again. DLSS then appears under
  Upscaling. NVIDIA's license applies to it.

## Source and credits

`source/` holds the port's own code, its configuration and build scripts, and the changes
made to the ReXGlue SDK. The translated game code is not included there; it is generated from
your own game. See `CREDITS.md` and `LICENSE.txt`.

## Licenses

The port's own code is free and open source (MIT). It uses other people's work under their own
licenses: see `LICENSE.txt` and `CREDITS.md`. This software contains source code provided by
NVIDIA Corporation. The game itself belongs to its owners and is not covered by any of these.

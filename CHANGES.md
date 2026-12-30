# Motocross Madness Recomp: changes

What this PC version adds or fixes compared to the original Xbox 360 game. Current as of
29 December 2026.

## New in 1.1

- RecompLauncher support: `recomplauncher.json` in the release, a setup without a window
  (`--prepare`), and the Update box hidden when the game is run from RecompLauncher, which
  updates it itself.

## Rendering

- A native Direct3D 12 renderer draws the game, its menus and its HUD. The Xbox 360 way of
  drawing is still there as the **Emulated** renderer (experimental, under Recomp Settings >
  Advanced).
- Any resolution, from 0.5x to 3x of 720p, or Auto to match the window.
- Aspect ratios: Auto, 16:9, 16:10, 21:9, 32:9. Wider screens show more of the world; nothing
  is stretched.
- Anti-aliasing: the game's SMAA, TAA or off.
- Upscaling: FSR 1 and FSR 3.1; DLSS (NVIDIA RTX only) when its DLL is added, as
  the release does not include it. Sharpening, 0% to 100%.
- Anisotropic filtering up to 16x.
- Ambient occlusion: SSAO or HBAO+, with adjustable strength.
- Screen space reflections on the sea, puddles, bikes and riders' gear, at quarter, half or full
  resolution.
- Shadows: quality up to 4096, soft and distance-based (PCSS) filtering, longer distance.
- Draw distance for scenery, spectators and grass. Grass can be turned off.

## Frame rate

- 30 (original), 60 or 120 frames a second. These are real frames: the game itself updates that
  often.
- Fixed for the higher rates: crashes on landings and bumps, steering in the air, air boost,
  menu scrolling and HUD animation speed.
- Nearby ground textures are redrawn 30 times a second at most, as the game was made to.

## Menus and HUD

- **Recomp Settings**, a menu in the game's own style under Help & Options. Changes apply at
  once, except Skip Intro.
- Presets: Default (suits handhelds), Performance, High, Ultra. Custom shows when you change
  something.
- Window: borderless, windowed or fullscreen (Alt+Enter switches).
- HUD: keep to 16:9 or move to the screen edges, adjust its opacity, hide the start vignette.
- Skip Intro.
- **Achievements** page on the main menu: every achievement, the ones you have lit and the
  rest dimmed, with how to get each. (The game relied on the Xbox 360's own screen. An
  achievement unlocking has not been checked yet.)
- **RECOMP** on the logo: under MADNESS on the main menu, and in place of "featuring Avatar
  FameStar" on the title screen (Native renderer).

## Riders and profiles

- Real Xbox 360 avatar parts, taken from your system update.
- The game asks who is playing when it starts. **Profiles and Avatar** on the main menu: several riders (Rider 1, Rider 2, ...), each with their own
  save, achievements and avatar. Add, switch, reset progress or delete; reset and deleted
  saves are moved to `user/deleted`, not erased. Adding a profile, and deleting the one you are
  playing, warn that the game will restart and ask first. (New; the warnings are not yet tried
  in the game.)
- **Customize Avatar** in the game: hair, face, face shape, body, top, pants and shoes, shown on
  your rider as you change them. A saves, B goes back, Y resets the
  parts to the first of each. The list scrolls. (New; face shape and
  scrolling are not yet tried in the game.)

## Setup

- One folder. The setup asks for your game file and system update, unpacks them and starts the
  game. No game or Microsoft files are included.
- **Update** box in the setup window: pick a newer release's zip and press Start update. Saves,
  settings and unpacked game files stay.
- **Add to Steam** button, and a **Record a performance log** checkbox for reporting problems.
- Windows, and Steam Deck / Linux through Proton (handheld tested on Legion Go S with SteamOS).

## Fixes

- The sea shows again where the game asks whether it can be seen, and reflects the world.
- Crashes on leaving a race and on Exit Game, and the "Title exited" box on exit.
- Tiles shuffling on the ground, flickering grass and shadows cut off at screen edges.
- Scenery and textures popping or turning plain after looking away.

## Cleaned up for the first release

- Development switches and leftovers of the old launcher removed, and the extra logging. The
  optional performance log stays.

## Known issues

- Above 30 frames a second, waterfalls in Australia may flicker now and then.
- The first races can stutter while graphics shaders are prepared.
- Some particles and fog flicker slightly.
- When the rider's face is dirty, the eyebrows can look the wrong shape until the expression changes.
- A shadow is sometimes cut off a little at the bottom edge of the screen.
- Distant shadows end sooner than the large maps would like.

## Licenses (29 December)
- The port's own code is now under the MIT license. LICENSE.txt has the notices of everything the
  game uses, and the source of the LGPL libraries (FFmpeg, libmspack) is offered.
- libmspack is its own file (moto_mspack.dll). DLSS is no longer included; you can add it.

## Fixes (29 December)
- Achievements in the pause menu now opens the same list as in the main menu.
- Handhelds: Default or Performance, and 60 FPS at most.
- The shader compiler is Microsoft's official one, one file instead of two.
- Launcher: the game now starts from Steam on a handheld (Proton). If a start fails, the message says why.

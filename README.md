# Motocross Madness Recomp (unofficial PC port)

A native PC build of Motocross Madness (Xbox 360, XBLA), made by static recompilation with
[ReXGlue](https://github.com/rexglue/rexglue-sdk) and then given its own **native Direct3D 12
renderer**: the game's graphics are drawn directly on the PC instead of through an emulated
Xbox 360 graphics chip. Extra features and enhancements are built on top.

This is a free fan project, not affiliated with or endorsed by Microsoft, Hello There Games or
any other owner of the game. **No game files are included. You need your own.**

<img src="images/main-menu.jpg" alt="Main menu" width="100%">

## What's added

### Main menu
**Achievements** and **Profiles and Avatar** work from the main menu. Entries that need Xbox LIVE (Multiplayer, Avatar FameStar,
Leaderboards, Download Content) are dimmed.

### Recomp Settings
A settings menu in the game's own style, under Help & Options: **presets** (Default, Performance,
High, Ultra), **Display**, **Graphics**, **HUD** (position and opacity) and **Advanced**. It also
has window modes and Skip Intro.

<img src="images/recomp-settings.jpg" alt="Recomp Settings menu" width="70%">

### Graphics
- A native Direct3D 12 renderer (the Xbox 360 way of drawing stays available as "Emulated",
  marked experimental under Advanced)
- Resolution from 0.5x to 3x of 720p, or Auto
- Temporal anti-aliasing (TAA) or the game's SMAA
- FSR 1 and FSR 3.1, with sharpening; DLSS (NVIDIA RTX) if you add NVIDIA's `nvngx_dlss.dll`
  yourself, by downloading the DLL and putting it in the `game` folder, next to `motocross.exe`
- Anisotropic filtering up to 16x
- Ambient occlusion: SSAO or HBAO+
- Screen space reflections on water, puddles, bikes and riders
- Higher quality, softer and longer-range shadows
- Longer draw distance for scenery, spectators and grass

**Default compared with Ultra:**

| Default | Ultra |
|---|---|
| <img src="images/temple-default.jpg" alt="Default" width="100%"> | <img src="images/temple-ultra.jpg" alt="Ultra" width="100%"> |

| Default | Ultra |
|---|---|
| <img src="images/sunset-default.jpg" alt="Default" width="100%"> | <img src="images/sunset-ultra.jpg" alt="Ultra" width="100%"> |

### Aspect ratios
16:9, 16:10, 21:9, 32:9 or Auto. Wider screens show more of the world; nothing is stretched.

**32:9**

<img src="images/aspect-32-9.jpg" alt="32:9" width="100%">

| 21:9 | 16:10 |
|---|---|
| <img src="images/aspect-21-9.jpg" alt="21:9" width="100%"> | <img src="images/aspect-16-10.jpg" alt="16:10" width="100%"> |

### Frame rate
30 (original), 60 or 120 real frames a second, with fixes for physics, landings, air steering,
boost, menus and HUD at the higher rates.

### Profiles and your rider
The game asks who is playing when it starts. Add riders, each with their own save, and customize
each one's avatar in the game: hair, face, face shape, body, top, pants and shoes (A saves, Y
resets). You are warned before anything that restarts the game.

| Profiles | Customize Avatar |
|---|---|
| <img src="images/profiles.jpg" alt="Profiles" width="100%"> | <img src="images/avatar.jpg" alt="Customize Avatar" width="100%"> |

### Achievements
All of them on their own page; the ones you have are lit, the rest dimmed.

<img src="images/achievements.jpg" alt="Achievements" width="70%">

## Steam Deck and Linux handhelds

Runs through Proton; tested on a Legion Go S (Z1 Extreme). On handhelds, stay on the
**Default** or **Performance** preset, and treat **60 FPS** as the most to aim for (not 120).

A tutorial lap on the Legion Go S at its native 1920x1200 (Resolution: Auto) and 20 W TDP, with
the frame rate set to 120 to show the headroom:

| Preset | Typical frames a second | Range |
|---|---|---|
| Default | 81 | 65 to 100 |
| High | 61 | 49 to 74 |
| Ultra | 37 to 41 | 28 to 47 |

Default holds 60 with room to spare, High drops under 60 at times, and Ultra is a 30 FPS choice.

## What you need

| File | Notes |
|---|---|
| Motocross Madness (XBLA, title ID 58410B0F) | Your own copy |
| Xbox 360 system update, unpacked | 2.0.13604.0 or 17559; has the avatar parts |
| Your Xbox 360 avatar file | Optional, see the "Your Avatar" folder |

Also: Windows 10 or 11 (64-bit) with a DirectX 12 card, or SteamOS / Linux with Proton, and
about 2 GB of free space.

## Install

Download `Motocross Madness.zip` from the Releases page.

1. Unzip it somewhere you can write to (not Program Files).
2. Run **Motocross Madness.exe** (the setup launcher).
3. Pick your game file and your system update folder, press **GENERATE**, then **PLAY**.

On a Steam Deck or other Linux handheld, run **Motocross Madness Setup** in Desktop Mode instead,
press **GENERATE**, close Steam, press **Add to Steam** and start the game from Steam.

The setup launcher also has:
- **Add to Steam** (close Steam first)
- **Update**, to install a newer release from its zip
- **Open game folder**, to find the program once it has been generated
- **Record a performance log**, for reporting problems

After setup the program starts the game straight away. To get the launcher back, for example
to turn the log on or off, run **Set Up Launcher.bat** (in Steam, add `--setup` to the launch
options).

**Updating:** run **Set Up Launcher.bat**, pick the new release zip under **Update** and press
**Start update**. No unzipping or copying, and saves and settings stay.

**Reporting a problem:** turn the log on, play until it happens, and send the newest file in
`game/logs` with `game/recomp_settings.ini`.

## Known issues

- Above 30 frames a second, waterfalls in Australia may flicker.
- The first races can stutter while graphics shaders are prepared.
- Some particles and fog flicker slightly.
- When the rider's face is dirty, the eyebrows can look the wrong shape until the expression changes.

## Credits

**Built with**
- [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk) and [Xenia](https://github.com/xenia-project/xenia):
  the recompiler and the Xbox 360 runtime
- [Skate 3 Recomp](https://github.com/mchughalex/skate3recomp) and
  [XenosRecomp](https://github.com/hedge-dev/XenosRecomp): the base for the native renderer and
  shader conversion
- [Nacho-recomp](https://github.com/Otakinho-Radiscal/Nacho-recomp) and Kixenia: the avatar support
- AMD FidelityFX (FSR) and NVIDIA (DLSS, HBAO+): upscaling and shading
- DirectX Shader Compiler, FFmpeg, libmspack, SDL and Dear ImGui

**Ideas and reference**
- [Unleashed Recompiled](https://github.com/hedge-dev/UnleashedRecomp),
  [Tekken 6 XEX Recomp](https://github.com/PotatoRecomp/Tekken6-XEXRecomp) and re:Blue

Full details and licenses: [CREDITS.md](CREDITS.md). To build it yourself, see [BUILDING.md](BUILDING.md).

## License

The port's own code is MIT ([LICENSE](LICENSE)). Other work keeps its own license (`LICENSE.txt` in the download,
`CREDITS.md`). Each release also carries the FFmpeg
source it was built from (LGPL). The game is not covered
and no game files are included.

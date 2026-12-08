Xash3D FWGS rendering in OpenRemix (Linux, x64)
===============================================

Plays Half-Life, and also Blue Shift, Opposing Force and Counter-Strike 1.6.
Half-Life is the most tested.

Requirements
------------
- Half-Life from Steam (the Linux or Windows version; either works), and Blue
  Shift, Opposing Force or Counter-Strike if you want to play those.
- An up-to-date x64 Linux distribution: this build is made on Arch Linux, so it
  needs a recent glibc and libstdc++ (Arch, CachyOS, Fedora and similar).
- A GPU with hardware ray tracing and a current Vulkan driver (Vulkan 1.3):
  NVIDIA's proprietary driver, or Mesa's RADV for AMD.
- The Vulkan loader (libvulkan.so.1), which your distribution installs with the
  driver. SDL3 is included.

Install
-------
1. Extract this archive to a folder of its own, e.g. ~/Games/Xash3D-OpenRemix
   (not inside your Steam folder).

2. Run ./XashOpenremix.sh

   The launcher finds Half-Life in your Steam libraries by itself and reads its
   content from there; nothing is copied or changed in your Steam folder. If it
   can't find it, tell it where Half-Life is:

     HL_DIR="/path/to/steamapps/common/Half-Life" ./XashOpenremix.sh

3. HIGHLY RECOMMENDED: XashRT content
   (https://github.com/sultim-t/xash-rt/releases/tag/1.0.5) has material
   settings, replacement textures and hand-placed lights for Half-Life. It's
   not included, but this build uses it if present: download
   hl1-rt-resources.zip and extract its "rt" folder next to XashOpenremix.sh.

Blue Shift, Opposing Force and Counter-Strike
---------------------------------------------
Give the launcher the game's folder name:

  ./XashOpenremix.sh bshift     Blue Shift
  ./XashOpenremix.sh gearbox    Opposing Force
  ./XashOpenremix.sh cstrike    Counter-Strike

Counter-Strike runs on CS16Client, an open-source rebuild of its game code
(with ReGameDLL_CS for the server and YaPB bots), included here.

Anything after the game is passed to the engine, e.g.
./XashOpenremix.sh valve +map c1a0.

Settings
--------
- Ray tracing options: Options > Ray Tracing.
- Console variables start with rt_ (rt_beam_light, rt_light_shafts, ...).
- Alt+X (or F12) opens all of OpenRemix's settings.
- Ray-traced audio (best on headphones): Options > Audio. Console variables
  start with s_rt_ (s_rt 0 switches back to the original sound).

Saves, settings and screenshots go in the game folders next to the launcher
(valve, bshift, ...). OpenRemix's profiles are in openremix/profiles.

Known issues
------------
- The XashMod mod (rtx-remix/mods/XashMod: extra lights and material
  settings) is not loaded on Linux yet.

Source and licenses
-------------------
- Xash3D FWGS with the OpenRemix renderer (GPL-3.0-or-later):
  https://github.com/Veitaserum4/xash3d-fwgs-openremix
  Menu (GPL-2.0-or-later): https://github.com/Veitaserum4/mainui_cpp
  (branch openremix).
- OpenRemix runtime (Apache-2.0): https://github.com/OpenRenderCollective/OpenRemix
- hlsdk-portable game code (Half Life 1 SDK License, Valve; free
  distribution only): https://github.com/FWGS/hlsdk-portable
  (Blue Shift: branch bshift; Opposing Force: branch opfor).
- CS16Client (GPL-2.0-or-later, with an exception for linking with the
  Half-Life engine): https://github.com/Velaron/cs16-client
  It includes ReGameDLL_CS (GPL-3.0): https://github.com/rehlds/ReGameDLL_CS
  and YaPB (MIT): https://github.com/yapb/yapb
- Steam Audio (Apache-2.0, Valve): https://github.com/ValveSoftware/steam-audio
- SDL3 (zlib) and OpenRemix's other components are under their own licenses:
  see licenses/.

Half-Life is a trademark of Valve Corporation. This project is not affiliated
with or endorsed by Valve.

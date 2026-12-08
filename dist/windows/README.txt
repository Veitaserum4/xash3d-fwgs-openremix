**Xash3D FWGS rendering in OpenRemix (Windows, 64-bit)**

Plays Half-Life, and also Blue Shift, Opposing Force and Counter-Strike 1.6.
Half-Life is the most tested.

**Requirements**
------------
- Half-Life (Steam), and Blue Shift, Opposing Force or Counter-Strike if you
  want to play those.
- Windows 10/11, 64-bit.
- A GPU with hardware ray tracing and a current driver (Vulkan 1.3).
- Microsoft Visual C++ Redistributable 2015-2022 (x64), which most PCs already have:
  https://aka.ms/vs/17/release/vc_redist.x64.exe


**Install**
-------
1. Extract this archive to a folder of its own, e.g. C:\Games\Xash3D-OpenRemix
   (not inside your Steam folder).

2. Find your Half-Life folder: in Steam, right-click Half-Life >
   Manage > Browse local files

3. Copy its "valve" folder into the Xash3D-OpenRemix folder, next to
   xash3d.exe. Windows merges it with the "valve" folder already there; if it
   asks about files with the same name, choose to skip them (keep this
   archive's 64-bit game code in valve\cl_dlls and valve\dlls).

3 (a). **HIGHLY HIGHLY RECOMMENDED** you install XashRT content
  https://github.com/sultim-t/xash-rt/releases/tag/1.0.5 made material
  settings, replacement textures and hand-placed lights for Half-Life. They are
  not included, but this build uses them if present: download hl1-rt-resources.zip from XashRT's [releases ](https://github.com/sultim-t/xash-rt/releases/tag/1.0.5)and
  extract its "rt" folder next to xash3d.exe.

4. Run XashOpenremix.bat
   (or start xash3d.exe and choose OpenRemix under
   Options > Video Modes > Renderer).

Steam updates leave these files alone. To uninstall, delete the files this
archive added.


**Blue Shift, Opposing Force and Counter-Strike**
-------------------------------------------
Install Half-Life first (above). Then, for each game you own:

1. In the same Half-Life folder from step 2, find the game's folder:
   - Blue Shift: "bshift"
   - Opposing Force: "gearbox"
   - Counter-Strike: "cstrike"

2. Copy that folder into the Xash3D-OpenRemix folder, next to xash3d.exe.
   As with "valve", if Windows asks about files with the same name, choose to
   skip them (keep this archive's 64-bit game code).

3. Run XashOpenremix-BlueShift.bat, XashOpenremix-OpposingForce.bat or
   XashOpenremix-CounterStrike.bat.

Counter-Strike runs on CS16Client, an open-source rebuild of its game code
(with ReGameDLL_CS for the server and YaPB bots), included here.


**Included mod**
------------
rtx-remix\mods\XashMod\mod.usda is an OpenRemix mod for Half-Life (material
overrides and lights), loaded automatically. Delete its folder to play without
it; other OpenRemix mods go beside it in rtx-remix\mods.





**Settings**
--------

- Ray tracing options: Options > Ray Tracing.
- Console variables start with rt_ (rt_beam_light, rt_light_shafts, ...).
- Alt+X opens all of OpenRemix's settings.
- Ray-traced audio (best on headphones): Options > Audio. Console variables
  start with s_rt_ (s_rt 0 switches back to the original sound).

**Source and licenses**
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
- Third-party components (SDL3, OpenUSD, oneTBB, NVIDIA DLSS, AMD
  FidelityFX, Intel XeSS, ...) are under their own licenses: see licenses\.

Half-Life is a trademark of Valve Corporation. This project is not affiliated
with or endorsed by Valve.

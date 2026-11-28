**Xash3D FWGS rendering in OpenRemix (Windows, 64-bit)**

Only Half Life 1 has been tested, I intend to test and add support for Blue Shift and Opposing force in the future

**Requirements**
------------
- Half-Life (Steam).
- Windows 10/11, 64-bit.
- A GPU with hardware ray tracing and a current driver (Vulkan 1.3).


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

**Source and licenses**
-------------------
- Xash3D FWGS with the OpenRemix renderer (GPL-3.0-or-later):
  https://github.com/Veitaserum4/xash3d-fwgs-openremix
  Menu (GPL-2.0-or-later): https://github.com/Veitaserum4/mainui_cpp
  (branch openremix).
- OpenRemix runtime (Apache-2.0): https://github.com/OpenRenderCollective/OpenRemix
- hlsdk-portable game code (Half Life 1 SDK License, Valve; free
  distribution only): https://github.com/FWGS/hlsdk-portable
- Third-party components (SDL3, OpenUSD, oneTBB, NVIDIA DLSS, AMD
  FidelityFX, Intel XeSS, ...) are under their own licenses: see licenses\.

Half-Life is a trademark of Valve Corporation. This project is not affiliated
with or endorsed by Valve.

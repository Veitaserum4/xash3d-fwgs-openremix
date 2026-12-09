# Changelog

Releases of Xash3D FWGS + OpenRemix. Download them from the [releases page](https://github.com/Veitaserum4/xash3d-fwgs-openremix/releases); each archive's README has the install steps.

## V1.3

### New
- **Linux.** A Linux x64 build is now available, next to the Windows one. It's built on Arch Linux, so it needs an up-to-date distribution (Arch, CachyOS, Fedora and similar). The launcher finds Half-Life in your Steam library by itself. See the README in the archive.
- **Ray-traced audio.** Sound now travels through the map, using Valve's [Steam Audio](https://valvesoftware.github.io/steam-audio/). Headphones recommended.
  - **3D sound (HRTF).** You can tell whether a sound is above, below, in front of or behind you.
  - **Walls muffle what's behind them,** depending on the material. Thin wood and glass let more through than concrete. A closed door blocks sound; an open one doesn't.
  - **Reverb comes from the room you're in,** traced through the map's actual geometry and surfaces, instead of the map's preset room effects. Vents, offices, hangars and the outdoors each sound like themselves.
  - **Distant sounds lose their highs,** as they do through air.
  - Settings are under **Options > Audio**: ray-traced audio on or off, HRTF, reflections and quality. Console variables start with `s_rt_` (`s_rt_reverb_gain`, `s_rt_reverb_lowcut`, ...). `s_rt 0` switches back to the original sound.
- **Physics,** using [Box3D](https://github.com/erincatto/box3d). It's only for show: nothing you or the AI do depends on it.
  - **Debris and shell casings** tumble, roll down stairs and pile up, with impact sounds. They stay 10 seconds by default, or until there are too many.
  - **Gibs** bounce off walls and each other, leave blood where they hit, and settle.
  - **Ragdolls.** Monsters and players go limp when they die and fall where physics takes them: down stairs, over railings, against walls. The shot or blast that killed them throws them.
  - Explosions, bullets, doors and walking push everything around.
  - Settings are under **Options > Physics**: each kind on or off, how long debris stays, the limits, and how stiff ragdolls are. Console variables start with `cl_phys_`, `cl_ragdoll` and `sv_phys_`.
- **Caustics on glass.** Options > Ray Tracing can now turn caustics on for glass as well as water.
- **Updated to the latest Xash3D FWGS.** This brings:
  - copy, paste and text selection in the console;
  - gamepad presets that recognise Steam, PlayStation and Xbox controllers;
  - sturdier save games;
  - many smaller fixes.
- **Updated OpenRemix,** with faster lighting and better-looking layered glass and sprites.

### Fixes
- **Typing works in the menus** (player name, server passwords and other text fields).
- **Alt+X opens the OpenRemix overlay** as well as closing it.
- **The mouse stays captured in Counter-Strike,** so you can look around.
- **Muzzle flashes no longer linger on the gun or stack up** after shooting.
- **Better frame rate on busy servers.** Player and monster models were rebuilt from scratch every frame instead of being updated, and the old copies piled up for as long as you played. With many players this cost a lot of frame rate.

### Known issues
- On Linux, the included XashMod mod (extra lights and material settings) is not loaded yet.

### Updating from the previous release
Extract this release over your install. If Windows asks about files with the same name, replace them.

This replaces `openremix/profiles/Default.conf`, whose only change is turning off "Sky glows" for the raster fog (Alt+X > Volumetrics) while a bug there is being fixed. If you've customised your profile, keep your copy instead and turn that option off yourself.

## V1.2

### New
- **Blue Shift, Opposing Force and Counter-Strike 1.6 are playable.** Copy the game's folder from your Steam Half-Life install (`bshift`, `gearbox` or `cstrike`) next to `xash3d.exe`, then run its launcher (`XashOpenremix-BlueShift.bat`, `XashOpenremix-OpposingForce.bat` or `XashOpenremix-CounterStrike.bat`).
- Counter-Strike runs on CS16Client, an open-source rebuild of its game code.
- **Faster rendering,** from performance improvements to OpenRemix.
- Blue Shift and Opposing Force support is still experimental: both are quite dark for now.

### Fixes
- **Smoke and Bullsquid spit have their own colour again.** Both were drawn dark red. Smoke fades out properly too.
- **Fire and flames on models glow, with no black square around them,** for example a Molotov's fire on the floor on Counter-Strike servers.
- **No more seams around doors, the intro tram and other moving parts of a map.**
- **The sky box no longer shows its edges.**
- **No more boxes floating in Xen's sky** in Interloper and other Xen maps.

## V1.1

### Fixes
- **Less flicker and splotchy lighting while moving.** ORCA is now off in the default profile.
- **Lamps are no longer blown out.** Light textures now glow at the same brightness as XashRT's lamps.
- **The volumetrics "Light glow" setting is kept.** It no longer resets to 0.05.
- **No more seams in map geometry.** Light was leaking through hairline cracks between faces.
- **No more flicker where a brush sits against a wall.**
- **The glass on the water tanks in Anomalous Materials no longer flickers, vanishes or clips into the water.**
- **Blood is more reflective.**
- **Your reflection shows Gordon.** He wears the HEV suit once you have it. With XashRT installed, he appears without the suit before you get it.
- **DLSS 5 DLLs are built in.**

### Updating from the previous release
Extracting this release over your install replaces `openremix/profiles/Default.conf` with the new defaults. If you've customised that profile and want to keep it, keep your copy instead and turn off ORCA in the overlay (Alt+X).

## V1.0

First release: Half-Life path traced through OpenRemix, on Windows x64.

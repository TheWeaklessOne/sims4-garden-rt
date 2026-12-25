# AGENTS.md: Garden RT for The Sims 4

Notes for AI agents that install, troubleshoot or develop this project. Humans: start at [README.md](README.md).

## What this is

A mod for **The Sims 4** (Windows, DirectX 11, Steam app 1222670 or EA app). It adds ray traced reflections, shadows and
light and replaces the game's anti-aliasing with **NVIDIA DLAA or DLSS**.

- `garden-rt.addon64`, a ReShade add-on in `Game\Bin`, does the rendering. `GardenLamps.ts4script` in `Mods` tells it
  where lamps, fires and windows are. Two generated `.sgr` files and two generated packages set the game's own options.
- Status: v1.0.0. Tested in the game on one PC: Windows 11, RTX 4080 SUPER, 2560x1440, Steam build 27402457.

## Facts an installer needs

| Item | Value |
|---|---|
| Release | [Garden-RT-v1.0.0.zip](https://github.com/TheWeaklessOne/sims4-garden-rt/releases/download/v1.0.0/Garden-RT-v1.0.0.zip), checksum in the same place with `.sha256` |
| Game version | `Game\Bin\TS4_x64.exe` 1.130.87.1020, Steam build 27402457. Others bring a warning. The install is refused, also with `-Force`, when a value to change in `GraphicsRules.sgr` is another one. Changed light tables are left out with a warning |
| GPU | NVIDIA RTX. Anything else is refused unless `-Force` is given, and then the picture is worse than before |
| Windows | 10 version 2004 (build 19041) or newer |
| Downloads | `ReShade_Setup_6.9.1_Addon.exe` from reshade.me, `nvngx_dlss.dll` 310.9.16 from NVIDIA/DLSS, pinned in `manifest.json`. Files of the same name next to `INSTALL.cmd` are used instead |
| Written to `Game\Bin` | `dxgi.dll` (ReShade), `ReShade.ini`, `ReShadePreset.ini`, `garden-rt.addon64`, `GardenRT\garden-rt.ini`, `GardenRT\nvngx_dlss.dll`, `GardenRT\logs\` |
| Written to `Documents\Electronic Arts\The Sims 4` | `ConfigOverride\GraphicsRules.sgr`, `ConfigOverride\Ts4CommonRules.sgr`, `Mods\Garden\*.package`, `Mods\GardenLamps\GardenLamps.ts4script`. The folder name follows the language of the game |
| Record and backups | `%LocalAppData%\GardenRT\install.json`, `backup\` |
| Settings the player has to switch on | Game Options, Other: custom content and script mods. Graphics: Ultra |

## Install

1. Download the zip and compare its SHA-256. Extract it outside the game folder. Work in the folder with `garden-rt.ps1`,
   in Windows PowerShell 5.1 or PowerShell 7.
2. Check, and tell the user if something does not fit:
   - `Get-Process TS4_x64, TS4_DX9_x64 -ErrorAction SilentlyContinue` returns nothing. Ask the user to close the game.
   - The PC has an RTX card and the game has the version above. In another version the mod may stay off or draw wrong,
     let the user decide.
   - `.\garden-rt.ps1 status` shows whether a copy is installed. Installing over it is an update and keeps the settings.
3. Ask for the mode: DLAA (best picture), Quality or Balanced (faster).
4. `powershell -NoProfile -ExecutionPolicy Bypass -File .\garden-rt.ps1 install -Mode DLAA`. Exit code 0 is success. On an
   error nothing stays changed, and the message says what to do.
   - Game or profile not found, or several copies: `-Game "<folder>"`, `-UserFolder "<folder>"`.
   - `dxgi.dll` belongs to another mod: name it to the user. `-ReplaceDxgi` only with consent.
5. Repeat every line that starts with `!` to the user. Two of them need the player: mods switched off, DirectX 9.
6. Verify. The user starts the game and loads a household. Then `Game\Bin\GardenRT\logs\garden-rt.log` has
   - `game 1.130.87.1020, ReShade 6.9.1…, nvngx_dlss.dll 310.9.16.0`
   - no line with `problem:`
   - after a while in live mode a report with `rays=` and `dlss=` near 100 % in the line `speed fps=…`
   Menus, loading screens and the build catalogue may lower both numbers.

## Operate

Close the game first, except for `report` and the ini.

| Goal | Command |
|---|---|
| Show what is installed | `.\garden-rt.ps1 status` |
| Change the mode | `.\garden-rt.ps1 mode Quality` |
| Strength of an effect | edit `Game\Bin\GardenRT\garden-rt.ini`, read once a second |
| Zip for a bug report | `.\garden-rt.ps1 report`, or `-Out <folder>` |
| Remove | `.\garden-rt.ps1 uninstall` |

Never edit `Mode` in the ini by hand. The scene size in `GraphicsRules.sgr` has to change with it.

## Troubleshooting

Start with `garden-rt.log`. `garden-rt.1.log` to `garden-rt.4.log` are the sessions before it.

| Symptom | Likely cause | What to do |
|---|---|---|
| No `garden-rt.log` | ReShade did not load the add-on, or the game cannot write to its folder | Read `Game\Bin\ReShade.log`. In the second case it has a line about Garden RT, and the log is in `%LocalAppData%\GardenRT-logs`. Check with `status` that `dxgi.dll` is `ok`. An overlay or antivirus program may have replaced it |
| `problem: the game does not run in DirectX 11` | `forcedx9 = 1` in `Options.ini` | Switch back to DirectX 11 |
| `problem: another game version` | The game was updated | Remove the mod and wait for a new release |
| `unknown in the scene=` with entries | Shaders (vertex/pixel) nobody met in testing. A few on the supported game version are harmless, dozens mean another version | Compare the version in the log. If the picture is wrong, attach the report to an issue |
| `asyncScene errors=` goes up | Frames without geometry while a lot loads | Normal, as long as it stands still in play |
| `problem: the graphics device was removed` | Driver crash or timeout | Update the driver, remove overclocking, attach the report |
| `problem: this is not an NVIDIA card` | The game runs on the integrated card | Windows Settings, Display, Graphics: set `TS4_x64.exe` to high performance |
| `DLSS: scene-size-does-not-fit-mode` | `GraphicsRules.sgr` and `Mode` differ | Run `INSTALL.cmd` again |
| `DLSS failed: ngx-init` | Driver too old or `nvngx_dlss.dll` missing, the text after it says which | Update the driver, reinstall |
| `ray tracing failed:`, or `ray tracing:` with a status that stays | The text after it names the stage | Attach the report to an issue |
| No light from lamps, fires, windows | Script mods are off, or an old script is in `Mods` | Game Options, Other. Read `Mods\GardenLamps\garden-lamps.log` |
| Jagged edges | DLSS is not running, the mod switches off MSAA | See the `DLSS:` lines |
| Wrong picture in one place | One effect | Set the keys of the ini to 0 one after another, then take `DebugView` |

`DebugView`: 1 kind of surface, 2 normals, 3 contact shadows, 4 reflections, 5 indirect light, 6 source of reflections,
7 all changes on grey, 8 raw reflection of every ray cell, 9 gloss read from the game, 10 sun shadows, 11 shadow map of the game, 12 bounced sun,
13 softened shadow edges. 0 is the game.

## Safety rules for agents

- Do not delete files the installer did not write. `install.json` lists them. Let `uninstall` do it.
- Never copy NVIDIA's DLL or ReShade into the repository or a release.
- Do not touch saves. The mod needs no change there.
- Do not publish a report zip without the user's consent.
- Close the game before you install, remove or change the mode. Ask before you start it.

## Repository map

| Path | Purpose |
|---|---|
| `garden-rt.ps1`, `INSTALL.cmd`, `UNINSTALL.cmd`, `REPORT.cmd` | Installer, mode, status, report |
| `installer/` | Makes the `.sgr` files and packages from the player's copy of the game, `settings.json` has all changed values |
| `manifest.json` | Version, game version, pinned downloads, SHA-256 of `payload` |
| `payload/` | What is copied: built add-on, built script, ini files |
| `src/addon.cpp` | ReShade events, entry point |
| `src/garden_rt.h`, `reconstruction.h`, `surface.h` | One frame: start and stop, DLSS, ray tracing |
| `src/config.h`, `log.h`, `status.h`, `system_info.h` | Ini, log file, state changes, hardware |
| `src/gather/`, `alpha/`, `actors/`, `layers/` | Geometry of the scene by stream output, cutouts, buildings, memory of resting objects |
| `src/scene/`, `emission/`, `radiance/` | Scene for the ray tracer, glowing and coloured surfaces |
| `src/dxr/`, `glow/`, `lamps/` | Direct3D 12, rays and composition |
| `src/frame/`, `probe/`, `screen/` | Camera, depth, finding the interface, writing the picture back |
| `src/motion/`, `jitter/`, `reflection_motion/`, `reflection_map/`, `ngx/` | Motion vectors, camera shift, mirrors, water, DLSS |
| `src/glass/`, `hydro/`, `native_lighting/` | Glass, water, the light the game has already applied |
| `lamps/` | Source of `GardenLamps.ts4script` |
| `tests/`, `tools/` | Tests, build steps |

Tied to one game version:

- Every table with shader hashes, among them `*_table.h`, `programs.h`, `roles.h`, `pairs.inl`, `dxr/materials.h`. They
  were made from `Shaders_DX11.precomp` with SHA-256 `62ffab0f…`. The generators read the game's shader archive and are
  not part of this repository. The compiled shaders in the tables are new programs, for the ones written by hand the
  `.hlsl` lies beside the header.
- `GARDEN_GAME_BUILD` in `src/version.h` and `game` in `manifest.json`.
- `installer/settings.json`, it refuses tables with other original values.
- `_CATALOG` in the script, made by `lamps/build.py` from the light entries of the installed game.

Never hold a mutex across a D3D11 call or a COM `Release`. The game records command lists on worker threads and the main
thread waits for them.

## Develop and release

1. `build.cmd` builds `payload\garden-rt.addon64`. The first run downloads headers into `external\`. Same sources and
   tools give the same file.
2. `py -3.7 -I lamps\build.py --game "<game>"` builds the script, only needed after a change in `lamps\`.
3. `tools\Update-Manifest.ps1` writes the hashes of `payload` into `manifest.json`.
4. `tests\Test-Addon.ps1` loads the add-on through ReShade in a hidden test program: start, settings, resize, log, exit.
   `tests\Test-Installer.ps1 -RealGame "<game>"` runs the installer against made-up PCs in `build\`. It reads the
   rules and light tables of the real game and changes nothing there. `-Part 1-5` to `5-5` can run side by side.
5. Test in the game: hall, street at night with rain, mirror, pool, build mode, two lots in a row, exit. Compare with the
   mod removed.
6. Set the version in `src/version.h` and `manifest.json`, the tag in `README.md`, `AGENTS.md` and `llms.txt`, and add
   `CHANGELOG.md`. Commit, then `tools\Make-Package.ps1`. It takes the files from the commit, checks hashes and looks for
   private paths. Attach zip and `.sha256` to the GitHub release of the same tag, download them again and compare.
7. Commits use the GitHub noreply address.

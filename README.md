# Garden RT: ray tracing and DLSS for The Sims 4

Ray traced reflections, shadows and light for the DirectX 11 version of The Sims 4, together with NVIDIA DLAA or DLSS.
**Experimental · Windows · NVIDIA RTX · one game version.**

**Ask your agent**

```text
Install Garden RT v1.0.0 for The Sims 4 on this PC.
Read https://github.com/TheWeaklessOne/sims4-garden-rt/blob/v1.0.0/AGENTS.md and follow its install procedure.
Check my graphics card and the game version first and tell me if they do not fit.
Ask me which mode I want (DLAA, Quality or Balanced), before you close the game,
and before you replace a file of another mod. If you cannot find the game or its folder in Documents, ask me where it is.
At the end tell me what was installed, how I can check in the game that it works, and how to remove it.
```

**[Install manually](#install)**: close the game, extract the [zip](https://github.com/TheWeaklessOne/sims4-garden-rt/releases/download/v1.0.0/Garden-RT-v1.0.0.zip) and run `INSTALL.cmd`.

**[Agent guide](AGENTS.md)** · [Requirements](#requirements) · [Settings](#settings) · [Update or remove](#update-or-remove) · [Something is wrong](#something-is-wrong)

## Screenshots

Same save, same camera, highest graphics settings, 2560x1440. More of it in motion:
[43 second film](https://github.com/TheWeaklessOne/sims4-garden-rt/releases/download/v1.0.0/Garden-RT-comparison.mp4).

| The Sims 4 | Garden RT |
|---|---|
| ![A lit hearth: the fire lights the floor and the furniture casts shadows, without the mod](https://raw.githubusercontent.com/TheWeaklessOne/sims4-garden-rt/v1.0.0/docs/img/hearth-vanilla.jpg) | ![A lit hearth: the fire lights the floor and the furniture casts shadows, Garden RT](https://raw.githubusercontent.com/TheWeaklessOne/sims4-garden-rt/v1.0.0/docs/img/hearth-garden-rt.jpg) |
| ![Large hall: neon and furniture reflect in the dark floor, without the mod](https://raw.githubusercontent.com/TheWeaklessOne/sims4-garden-rt/v1.0.0/docs/img/hall-vanilla.jpg) | ![Large hall: neon and furniture reflect in the dark floor, Garden RT](https://raw.githubusercontent.com/TheWeaklessOne/sims4-garden-rt/v1.0.0/docs/img/hall-garden-rt.jpg) |
| ![Street at night in the rain, without the mod](https://raw.githubusercontent.com/TheWeaklessOne/sims4-garden-rt/v1.0.0/docs/img/street-vanilla.jpg) | ![Street at night in the rain, Garden RT](https://raw.githubusercontent.com/TheWeaklessOne/sims4-garden-rt/v1.0.0/docs/img/street-garden-rt.jpg) |
| ![Living room with a fireplace, without the mod](https://raw.githubusercontent.com/TheWeaklessOne/sims4-garden-rt/v1.0.0/docs/img/cabin-vanilla.jpg) | ![Living room with a fireplace, Garden RT](https://raw.githubusercontent.com/TheWeaklessOne/sims4-garden-rt/v1.0.0/docs/img/cabin-garden-rt.jpg) |
| ![Sports hall with a polished floor, without the mod](https://raw.githubusercontent.com/TheWeaklessOne/sims4-garden-rt/v1.0.0/docs/img/gloss-vanilla.jpg) | ![Sports hall with a polished floor, Garden RT](https://raw.githubusercontent.com/TheWeaklessOne/sims4-garden-rt/v1.0.0/docs/img/gloss-garden-rt.jpg) |
| ![Swimming pool by day, without the mod](https://raw.githubusercontent.com/TheWeaklessOne/sims4-garden-rt/v1.0.0/docs/img/pool-vanilla.jpg) | ![Swimming pool by day, Garden RT](https://raw.githubusercontent.com/TheWeaklessOne/sims4-garden-rt/v1.0.0/docs/img/pool-garden-rt.jpg) |

The parts that change the most, at 2x:

| The Sims 4 | Garden RT |
|---|---|
| ![Wet pavement around a street light, neon reflects in it, without the mod, 2x](https://raw.githubusercontent.com/TheWeaklessOne/sims4-garden-rt/v1.0.0/docs/img/street-2x-vanilla.jpg) | ![Wet pavement around a street light, neon reflects in it, Garden RT, 2x](https://raw.githubusercontent.com/TheWeaklessOne/sims4-garden-rt/v1.0.0/docs/img/street-2x-garden-rt.jpg) |
| ![Wall beside a fireplace, lit by the fire, without the mod, 2x](https://raw.githubusercontent.com/TheWeaklessOne/sims4-garden-rt/v1.0.0/docs/img/cabin-2x-vanilla.jpg) | ![Wall beside a fireplace, lit by the fire, Garden RT, 2x](https://raw.githubusercontent.com/TheWeaklessOne/sims4-garden-rt/v1.0.0/docs/img/cabin-2x-garden-rt.jpg) |
| ![Dark floor of the hall with the reflection of a neon column, a lamp and plants, without the mod, 2x](https://raw.githubusercontent.com/TheWeaklessOne/sims4-garden-rt/v1.0.0/docs/img/hall-2x-vanilla.jpg) | ![Dark floor of the hall with the reflection of a neon column, a lamp and plants, Garden RT, 2x](https://raw.githubusercontent.com/TheWeaklessOne/sims4-garden-rt/v1.0.0/docs/img/hall-2x-garden-rt.jpg) |

What to look for: floors, water and wet streets reflect the room and the people in it. Fireplaces, lamps, neon signs and
coloured screens light what is around them. Objects cast shadows from the sun, from lamps and from daylight behind a
window, and corners have contact shadows.

## Requirements

- Windows 11, or Windows 10 version 2004 or newer.
- An NVIDIA GeForce RTX card with a current driver. On AMD, Intel and GTX cards ray tracing does not start and the
  picture loses its anti-aliasing, so do not install the mod there.
- The Sims 4 **1.130.87.1020** (Steam build 27402457) in DirectX 11. The mod recognises the game's shaders, so with
  another version ray tracing can stay off or draw wrong.
- About 2.5 GB of free RAM and 1.5 GB of free video memory on top of what the game needs.

## Install

1. Download [`Garden-RT-v1.0.0.zip`](https://github.com/TheWeaklessOne/sims4-garden-rt/releases/download/v1.0.0/Garden-RT-v1.0.0.zip) ([SHA-256](https://github.com/TheWeaklessOne/sims4-garden-rt/releases/download/v1.0.0/Garden-RT-v1.0.0.zip.sha256))
   and extract the whole zip into any folder outside the game. GitHub's own source archives work as well.
2. Start the game once if you never have, then close it.
3. Run `INSTALL.cmd` and choose a mode. It finds the Steam or EA app copy, downloads ReShade 6.9.1 from reshade.me and
   `nvngx_dlss.dll` from NVIDIA's GitHub, and checks both files against pinned hashes. Windows may warn that the script is
   not signed. Administrator rights are not needed as long as you can write to the game folder.
4. In the game open **Game Options, Other** and tick **Enable Custom Content and Mods** and **Script Mods Allowed**.
   Restart the game. Without script mods lamps, candles and windows cast no traced light. Game updates switch both off.
5. In **Game Options, Graphics** use the Ultra preset. The mod changes only the highest levels.

If the game is not found, name the folder, without a backslash at the end:

```powershell
.\INSTALL.cmd -Game "D:\Games\The Sims 4" -UserFolder "D:\Docs\Electronic Arts\The Sims 4"
```

No internet on that PC? Put `ReShade_Setup_6.9.1_Addon.exe` and `nvngx_dlss.dll` next to `INSTALL.cmd`.

## Modes

Run `INSTALL.cmd` again to change the mode.

| Mode | What it does |
|---|---|
| DLAA | Full resolution, anti-aliasing by DLSS. The best picture. |
| Quality | The game is drawn at 2/3 of the width and height, DLSS does the rest. |
| Balanced | The game is drawn at 58 % of the width and height. |

Average frames per second on a GeForce RTX 4080 SUPER and Ryzen 7 7800X3D at 2560x1440. The game stops at 200, so close
to that number the real cost is higher than the table shows.

| Scene | Without the mod | DLAA | Quality | Balanced |
|---|---|---|---|---|
| Large hall | 197 | 160 | 197 | 197 |
| Street, night, rain | 197 | 133 | 181 to 185 | 170 to 196 |
| Kitchen with a mirror | 195 | 143 | 186 | 195 |
| Swimming pool | 194 | 164 | 193 | 189 to 190 |

Ranges come from two runs. On the street the slowest 1 % of frames ran at 67 fps with DLAA and at 138 fps without the
mod. The table, the pictures and the film come from the last development build. Version 1.0.0 was measured again with
DLAA and Quality: 164 and 196 in the hall, 137 and 189 on the street, 151 and 194 at the mirror, 178 and 195 at the pool.

## Settings

`Game\Bin\GardenRT\garden-rt.ini` has the strength of every effect. Everything except `Mode` can be changed while the
game runs, the file is read once a second. An update keeps your numbers.

| Key | Effect |
|---|---|
| `RayTracing` | 0 leaves only DLSS |
| `Reflections`, `AmbientOcclusion`, `IndirectLight` | strength from 0 to 1 |
| `SunShadows`, `LampLight`, `WindowShadows` | strength from 0 to 1 |
| `NeonLight`, `FireLight` | strength from 0 to 2 |
| `DebugView` | shows one part of the picture, for bug reports |

## Update or remove

Close the game and run `UNINSTALL.cmd`. Files that were there before come back. A file which another mod changed since then
is left alone and named. To update, run `INSTALL.cmd` of the new version, it replaces the old one.

**Remove the mod before a game update.** `ConfigOverride\GraphicsRules.sgr` and the packages in `Mods\Garden` are made for
one version of the game and would override newer data. If the update is already there, run `UNINSTALL.cmd` then.

| What | Where |
|---|---|
| Next to the game | `Game\Bin`: `dxgi.dll` (ReShade), `ReShade.ini`, `ReShadePreset.ini`, `garden-rt.addon64`, `GardenRT\` |
| In Documents, The Sims 4 | `ConfigOverride\GraphicsRules.sgr`, `ConfigOverride\Ts4CommonRules.sgr`, `Mods\Garden`, `Mods\GardenLamps` |
| Record and copies of replaced files | `%LocalAppData%\GardenRT` |
| Logs, only if the game cannot write to its own folder | `%LocalAppData%\GardenRT-logs` |

The game's own files and your saves are not touched. ReShade 6.9.1 or newer with full add-on support stays in place with
your settings. If another mod uses `dxgi.dll`, the installer stops. `INSTALL.cmd -ReplaceDxgi` replaces it until removal.

## Something is wrong

Run `REPORT.cmd` right after the problem. It puts `GardenRT-report-….zip` on your desktop: logs of the last five sessions,
settings, versions, hardware and crash entries of the game from the Windows event log. No saves and no pictures, and your
Windows name is replaced. Look through it, then attach it to an [issue](https://github.com/TheWeaklessOne/sims4-garden-rt/issues).

## How it works

- ReShade loads `garden-rt.addon64`. The add-on recognises the game's shaders by hash, reads camera, depth and materials
  from the draw calls and copies the geometry of the scene with stream output.
- A Direct3D 12 device on the same card builds the acceleration structures and traces the rays with DXR 1.1. Tables of
  the game's shaders tell which surfaces are glossy, cut out, transparent or glowing.
- The add-on moves the camera by a fraction of a pixel, builds motion vectors for Sims, plants, walls and mirrors, and
  hands the finished scene to DLSS before the game draws its interface. The interface stays untouched.
- `GardenLamps.ts4script` runs inside the game and tells the add-on where lamps, fires and windows of the lot are and
  whether they are on. It only reads.

## Known limits

- Tested on one PC, with the Steam version, in SDR. Other cards, 4K, ultrawide, HDR, laptops, the EA app copy and very
  long sessions were not tested.
- The reflection of an object that comes into view fades in within about a quarter of a second at 60 fps.
- A sold object can stay in shadows and reflections for up to 0.8 s, longer behind a wall or outside the view.
- Some candles, torches and lanterns give light while they are out. The bonfire from Get Together shows up in reflections
  but does not light the ground.
- Close up, edges between light and dark can show steps of two pixels. Some hearths show a thin dark line or a small
  unlit notch.
- With several mirrors in view, motion is followed only in the first.
- Lamps from packs newer than the mod cast no traced shadows.
- Balanced does not work in windows smaller than about 1104x621.
- Lighting mods that change the same tables clash with `Mods\Garden`. The installer names them.

## Build

`build.cmd` needs Visual Studio 2022 or newer with the C++ tools, the Windows 11 SDK and Python 3.9 or newer. It downloads
the ReShade and NVIDIA headers and writes `payload\garden-rt.addon64`. [AGENTS.md](AGENTS.md#repository-map) has the
map of the sources, the tests and the release steps.

## Issues and contributions

Bug reports with a `REPORT.cmd` zip are the most useful, also from cards and resolutions that worked. Pull requests are
welcome, please say what you tested in the game.

## Credits

- [ReShade](https://reshade.me) by Patrick Mours (crosire) and its add-on interface
- [NVIDIA DLSS](https://github.com/NVIDIA/DLSS)

Written with AI coding agents (Claude, GPT), directed and tested in the game by TheWeaklessOne.

## License

[MIT](LICENSE) © 2026 Daniil Teterin (TheWeaklessOne). ReShade and NVIDIA DLSS keep their own licences, see
[third-party notices](licenses/THIRD-PARTY-NOTICES.md). Free fan project, not made or endorsed by Electronic Arts, Maxis
or NVIDIA.

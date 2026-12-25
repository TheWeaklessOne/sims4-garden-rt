# Third-party notices

The MIT licence in `LICENSE` covers the code of Garden RT. It does not cover the parts below.

| Part | Where it is | Licence |
|---|---|---|
| [ReShade](https://github.com/crosire/reshade) add-on headers 6.8.0 by Patrick Mours | compiled into `garden-rt.addon64` | BSD 3-Clause, `ReShade-LICENSE.txt` |
| [NVIDIA DLSS SDK](https://github.com/NVIDIA/DLSS) 310.9.16, NGX headers and static library | compiled into `garden-rt.addon64` | NVIDIA RTX SDKs License, `NVIDIA-RTX-SDKs-LICENSE.txt` |
| ReShade 6.9.1 with full add-on support | downloaded by the installer from reshade.me, copied to the game as `dxgi.dll` | BSD 3-Clause |
| `nvngx_dlss.dll` 310.9.16 | downloaded by the installer from NVIDIA's GitHub repository, unmodified and signed by NVIDIA | NVIDIA RTX SDKs License |

This software contains source code provided by NVIDIA Corporation.

The repository and the release zip contain no NVIDIA DLL, no ReShade program and no file of the game.

What comes from the game:

- Garden RT recognises the game's shaders by hash and stores tables about them: which inputs they have, where their
  constants are, what kind of surface they draw. The compiled shaders in `src` are new programs. Some repeat a
  calculation of the game, for example the opacity test of a leaf, so that a ray meets the same shape.
- `GardenLamps.ts4script` contains numbers from the light entries of the game's lamps: colour, reach and place.
- `GraphicsRules.sgr`, `Ts4CommonRules.sgr` and the two packages in `Mods\Garden` are made on the player's PC from the
  player's own copy of the game.

Garden RT is a free fan project. Electronic Arts, Maxis, NVIDIA and the authors of ReShade did not make it and do not
endorse it. The Sims is a trademark of Electronic Arts Inc.

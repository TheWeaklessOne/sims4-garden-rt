# Release notes

## v1.0.0

First release. The picture and the installer are the same as in v1.0.0-rc.1.

- Tested in the game: hall, street at night in the rain, mirrors, pool, fireplaces, snow, a crowd, build mode, many lots
  in one session and the exit, with DLAA and with Quality. No crash and no error of the mod in the logs.
- The log no longer lists the ordinary menu, sky and effect shaders of the supported game version as unknown, and the
  list holds 96 entries instead of 24.
- The README shows the parts of the pictures that change the most at 2x.

## v1.0.0-rc.1 (prerelease)

First public build.

- Ray traced reflections, shadows and light for the DirectX 11 version of The Sims 4, with NVIDIA DLAA or DLSS.
- Installer with download and checksum of ReShade and DLSS, three modes, full removal.
- Logs of the last five sessions and `REPORT.cmd`, which packs them for a bug report.

The code was cleaned up for publication after the last test in the game. The cleaned build passed the offline tests on
the GPU and loads through ReShade in a test program. It has not run in the game yet.

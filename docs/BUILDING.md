# Building

This is written for developers, and is honest rather than easy: the scripts are the ones we use on Windows, with paths at their top that you must adapt. Nobody has rebuilt the port from this repository alone yet.

## What is here

| Folder | Content |
|---|---|
| `engine/` | Our versions of PS2Recomp's files, plus new ones, to lay over the commit named in `engine/BASE` |
| `android/` | Manifest, configure, build and packaging scripts |
| `tools/` | Analysis, measuring and generator tools (Python, C++) |
| `re/` | Names and modules found in the program |
| `web/reports/` | The server for bug reports (Cloudflare Workers) |
| `assets/` | Our touch button pictures |

Not here, because they come from the game: the disc, the translated C++, the generated microcode (`rumble_vu0_gen.inl`, `rumble_vu1_gen.inl`), and the dictionary of the game's texts. `engine/` has a short dictionary of our own texts instead.

## Outline

You need your own USA disc image, Android SDK 34 with NDK 28.2, a JDK, CMake, Python 3 and Ghidra with an Emotion Engine plugin.

1. Clone [PS2Recomp](https://github.com/ran-j/PS2Recomp) at `engine/BASE` to `vendor/wf/PS2Recomp`, and copy `engine/` over it.
2. `python -I tools/disc.py game.bin extract extracted/disc`
3. Export the function map with Ghidra, as described in [PS2RecompAIWorkflow](https://github.com/Ehren1337/PS2RecompAIWorkflow), and run `ps2_recomp` on `SLUS_201.74`. Functions reached only through pointers may be missing from the map: 0x12BED0, 0x1470F0, 0x147140, 0x1585A0, 0x1801D0 and 0x1817D0 must be in it.
4. Put the result in `ps2xRuntime/src/runner`, and make the microcode files with `tools/vu0gen.py` and `tools/vu1gen.py`.
5. `android/configure.ps1`, `android/build.ps1`, `android/apk.ps1`.

## Settings for developers

`files/rumble.cfg` on the phone holds `NAME=value` lines:

| Name | Effect |
|---|---|
| `PS2_HW_SCALE=3,3` | Resolution, times the PS2's |
| `PS2_RUMBLE_DEV_RACE=0 2 0` | Start in a race |
| `PS2_RUMBLE_DEV_FINISH=3` | Win three seconds after the start |
| `PS2_RUMBLE_DEV_AI=no-mercy` | The game drives |
| `PS2_VU_PROFILE=1` | Compare native vector code with the interpreter |

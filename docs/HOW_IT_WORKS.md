# How it works

## Static recompilation

An emulator translates PS2 code while the game runs. This port translates it once, on a computer:

```mermaid
flowchart LR
  D[Your disc] --> E[SLUS_201.74, MIPS code]
  E -->|Ghidra: function bounds| R[PS2Recomp]
  R -->|about 2,100 C++ files| C[Clang, ARM64]
  RT[Runtime in this repository] --> C
  C --> A[Android app]
```

Each MIPS function becomes one C++ function working on a structure that holds the PS2 registers and on a 32 MB array that stands for the PS2's memory. Clang then optimizes it like any other program, with link-time and profile-guided optimization. The translated C++ is derived from the game, so it is not in this repository.

The translation knows nothing about graphics or sound: a PS2 game writes to hardware. The **runtime** takes the place of that hardware and of Sony's operating system.

## The threads

| Thread | Job |
|---|---|
| EE | The game itself: rules, physics, drivers, menus |
| VU | The vector units: turning models into triangles on screen |
| GS | Drawing: PS2 graphics commands to Vulkan |
| Main | The window, our menus and touch controls (raylib) |
| Sound | Mixing voices and music |

EE, VU and GS form a pipeline. While the GS draws one picture the EE already computes the next.

## Vector units

The PS2 transforms its models on VU0 and VU1 with small programs (microcode) uploaded by the game. Interpreting those was the largest cost. They are now replaced by native ARM NEON code, in two ways: the hottest by hand, the rest by generators (`tools/vu0gen.py`, `tools/vu1gen.py`) that schedule the PS2 pipeline ahead of time. A replacement runs only if the microcode's hash matches, and each was compared with the interpreter, packet by packet, until there were no differences.

## Graphics

The first renderer copied the PS2's drawing pixel by pixel in compute shaders. It is accurate and far too slow for a phone. The current one, `gs_hw_backend.inl`, draws triangles with the GPU's own rasterizer:

- textures are decoded once and cached by a hash of their content
- shadows and blur buffers become real render targets, and the PS2's destination alpha test becomes stencil
- shaders are specialized per kind of drawing, on a background thread, with a general one as a stand-in
- finished pictures go to the screen through an `AHardwareBuffer`, without a copy through the CPU

## Changing the game

A hook replaces or wraps one translated function by its address. That is how the port gets a wider camera, its own menus, touch steering, Indonesian text and saves outside a memory card. The game keeps running its own menus and rules; we hide its drawing where ours is shown and answer in its place.

## The first start

`android_setup.inl` reads the ISO 9660 file system of the player's image (2048 or 2352 byte sectors), checks the program's CRC, and unpacks the files.

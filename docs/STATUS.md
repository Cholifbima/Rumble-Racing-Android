# Status

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="status/status-dark.svg">
    <img src="status/status-light.svg" width="100%" alt="Map of the PS2 libraries and hardware the game uses: 56% of the library functions in use are replaced by our own code, the rest is the original code compiled for the phone, none is emulated">
  </picture>
</p>

How much of the PS2's own software and hardware this port replaces, counted from the program on the USA disc (SLUS_201.74).

## Libraries

The game carries 683 functions of the PS2 libraries. 435 of them can be reached by the game, and each of those is one of these:

- **Our own code:** our runtime does the whole job (75 functions).
- **No longer needed:** only called from inside a function we replaced, so it never runs any more (168).
- **Original code, compiled:** the library's own code, translated to C++ ahead of time and compiled for ARM64 like the rest of the game (192).

No library function is emulated or interpreted. Replaced (the first two): **243 of 435, 56%**. Without the C library, which comes from GCC and has no PS2 hardware behind it: **242 of 325, 74%**.

| Library | Our own code | No longer needed | Original, compiled | Never called | Replaced, of those in use |
|---|---:|---:|---:|---:|---:|
| libkernel and SIF (the link to the second CPU) | 28 | 45 | 34 | 168 | 68% |
| libgraph | 15 | 4 | 2 | 0 | 90% |
| libmpeg, libipu | 8 | 103 | 2 | 15 | 98% |
| libpad | 12 | 7 | 4 | 11 | 83% |
| libcdvd | 8 | 7 | 3 | 28 | 83% |
| libmc | 4 | 1 | 38 | 3 | 12% |
| C library and math (from GCC, not Sony) | 0 | 1 | 109 | 23 | 1% |
| **All** | 75 | 168 | 192 | 248 | 56% |

"Replaced" does not mean complete. Some replacements only answer what the game needs to hear; the vibration calls of libpad, for example, do nothing. Functions the game never calls were left alone.

**How it is counted.** `tools/sdkmap.py` starts at the program's entry and follows calls, jumps and addresses taken. It reads only the program, so a function counted as in use is one the game *can* reach, not one we saw running. The disc has no symbols: where one library ends and the next begins is our reading, and the border of the C library is the least certain. Every function and its state: [functions.csv](status/functions.csv).

## Hardware

"Open problems" means players on several phones still report faults there. The others work on the phones we know of, with one exception: a crash inside the sound system of Android 11 on one phone (#767). That is not proof that they match a PS2 in everything.

| Group | Part | State | How |
|---|---|---|---|
| EE | R5900 | Original code, compiled | The main CPU's program is translated to C++ ahead of time and compiled for ARM64 |
| EE | FPU / MMI | Original code, compiled | Translated with the program; NEON for the wide instructions |
| EE | Kernel | Our own code | Threads, semaphores, interrupts and the other system calls are our own |
| EE | VU0 | Our own code | Its microprograms are NEON code; an interpreter checks them on their first runs and takes over for unknown ones |
| EE | DMAC | Our own code | Our own transfers between memory and the graphics path |
| EE | INTC | Our own code | Our own interrupts |
| EE | Timers | Our own code | Our own counters |
| GS / VU1 | GS | Ours, open problems | Drawn with Vulkan. Open: black or slow pictures on some PowerVR phones, much memory on some Mali phones, some effects |
| GS / VU1 | VU1 | Our own code | Its microprograms are NEON code; an interpreter checks them on their first runs and takes over for unknown ones |
| GS / VU1 | VIF | Our own code | Our own unpacking |
| GS / VU1 | GIF | Our own code | Our own packet reader |
| GS / VU1 | IPU | Our own code | Our own decoder for the films and loading pictures |
| IOP | IOP | Our own code | The second CPU is not emulated: the six drivers the game loads on it are replaced |
| IOP | SPU2 | Our own code | Our own mixer, with reverb; 64 voices instead of 48 |
| IOP | CDVD | Our own code | Reads the files of your own disc image from storage |
| IOP | Pads | Our own code | The SIO2 port: touch and Android gamepads |
| IOP | Cards | Our own code | Memory cards: saves are files on the phone |

The map is drawn by `tools/statusmap.py`. The sizes of the hardware boxes are only for reading. Not supported: the multitap (2 players only) and the USB keyboard driver on the disc, which the game never loads.

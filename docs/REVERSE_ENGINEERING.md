# Reverse engineering

All addresses are for the USA release (SLUS-20174, `SLUS_201.74`, SHA-256 `e3c2c19b5fdeeac9fb1f5a9b893346e7892e564796fa2f74fc40ae17a8ade594`). PAL and beta addresses differ.

## Method

1. **Static analysis.** `tools/analyze.py` walks the program: functions, calls, hardware registers, strings. Ghidra with an Emotion Engine plugin gave the function bounds the recompiler needs.
2. **Hypothesis.** Decompile a function, follow who calls it, guess a meaning.
3. **Proof.** Hook it in the running port and change something. A name counts as known only when the change was visible, for example filling a racer's skill slot and watching the car use it.

`re/names.csv` lists names with their evidence, `re/modules.csv` the regions of the program.

## Memory

| Start | End | Content |
|---|---|---|
| 0x00100000 | 0x001D7BB8 | Code |
| 0x001D7BB8 | 0x001EEF80 | Data |
| 0x001EEF80 | 0x0024B010 | BSS |
| 0x0024B010 | | Heap; 64 KB stack at the top |

GP 0x001F16F0, entry 0x00100008, `main` 0x00121620. Compiler: Metrowerks MIPS C 2.4.1.01. No symbols.

## Proven by hooks

| Address | Type | Meaning |
|---|---|---|
| 0x1F2280 | ptr[8] | Racers; their number is at 0x1F2270 |
| 0x1F22B8 | u32 | Race clock, 1200 ticks per second |
| racer+0x124 | s32[2] | Time left for the held skills, in ticks |
| racer+0x134 | u8[2] | Held skills, 0xFF empty |
| 0x17F790 | function | Updates one racer's skills |
| 0x17F500 | function | Uses a skill; kinds 0, 2, 3, 5 and 7 have a direction |
| 0x12B3A0, 0x12B890 | function | Draws, measures a text |
| 0x167C20 | function | The memory card check at the start |
| 0x1F2800 | u32[] | Button mask per action |

## From reading code, not proven

racer+0x136 number of active skills (at most 4), +0x138 their list, +0x120 active bits, +0x10C finish time; skill table 0x1EB7E0, 12 bytes per kind; car body +0xA14 roll and +0xA15 flip. The stunt rule of the game's own drivers is in 0x175AC0.

## Assets

See [ASSET_FORMATS](ASSET_FORMATS.md).

<p align="center">
  <img src="media/banner.png" alt="Rumble Racing for Android" width="100%">
</p>

<p align="center">
  <a href="../../releases/latest"><img src="https://img.shields.io/github/v/release/Cholifbima/Rumble-Racing-Android?label=download&color=ff7a1a&style=for-the-badge" alt="Download"></a>
  <a href="../../releases"><img src="https://img.shields.io/github/downloads/Cholifbima/Rumble-Racing-Android/total?color=2ea043&style=for-the-badge" alt="Downloads"></a>
  <img src="https://img.shields.io/badge/Android-10%2B-3ddc84?style=for-the-badge&logo=android&logoColor=white" alt="Android 10+">
  <img src="https://img.shields.io/badge/Vulkan-ARM64-ac162c?style=for-the-badge&logo=vulkan&logoColor=white" alt="Vulkan, ARM64">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL--3.0-blue?style=for-the-badge" alt="GPL-3.0"></a>
</p>

<p align="center">
  Rumble Racing (PS2, 2001) as a native Android app. The game's program is recompiled to ARM64 ahead of time and drawn with Vulkan; it does not run in an emulator.
</p>

<p align="center">
  <a href="../../releases/latest"><b>Download 1.1.1</b></a> ·
  <a href="docs/PLAYING.md"><b>How to play</b></a> ·
  <a href="#tested-phones"><b>Tested phones</b></a> ·
  <a href="#bahasa-indonesia"><b>Bahasa Indonesia</b></a>
</p>

> This project contains **no game data**. You need your own copy of the USA disc (SLUS-20174). It is a fan project, not affiliated with or endorsed by Electronic Arts. Rumble Racing and its content belong to their owners.

---

## Watch

<p align="center">
  <a href="https://github.com/Cholifbima/Rumble-Racing-Android/releases/download/v1.0/rumble-racing-android.mp4">
    <img src="https://raw.githubusercontent.com/Cholifbima/Rumble-Racing-Android/main/media/preview.webp" width="100%" alt="Rumble Racing running on an Android phone">
  </a>
</p>

<p align="center"><sub>Recorded on the phone itself; the game's own AI drives here so the stunt could be filmed. Click for the full video (47 seconds).</sub></p>

## Screenshots

<p align="center">
  <img src="media/race-1.jpg" width="32%" alt="Three cars drifting through a turn on True Grits">
  <img src="media/race-2.jpg" width="32%" alt="A power-up glowing on the car">
  <img src="media/race-3.jpg" width="32%" alt="Racing through town">
</p>
<p align="center">
  <img src="media/layout-editor.jpg" width="48%" alt="The touch layout editor">
  <img src="media/settings.jpg" width="48%" alt="Display settings">
</p>

<p align="center"><sub>Captured on a moto g57 power (Adreno 710): Ultra preset, 2048 x 1344, 60 fps.</sub></p>

## Status

<p align="center">
  <a href="docs/STATUS.md"><picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/status/status-dark.svg">
    <img src="docs/status/status-light.svg" width="100%" alt="Map of the PS2 libraries and hardware the game uses: 56% of the library functions in use are replaced by our own code, the rest is the original code compiled for the phone, none is emulated">
  </picture></a>
</p>

Of the PS2 library functions the game uses, **56% (243 of 435) are replaced by our own code**. The other 44% is the original code, compiled for the phone like the game itself. None is emulated. Click the map for the details.

## Features

**The game.** Every track and car of the PS2 game. About 60 fps on most tested phones, and 90 or 120 fps where the screen allows it. Widescreen races and menus, rendered at up to 2560 x 1792 (the PS2 draws 512 x 448). Autosave, save slots, and import of your PS2 saves.

**Touch controls.** The whole game plays on the touchscreen, no gamepad needed. Every button can be moved and resized. You can slide between gas, brake and drift, use a PS2 style stick, or turn on auto gas and auto steer. Gyro steering has five sensitivities.

**Online (test).** Race up to 8 players over the internet with an account and trophies, or with friends in a room with a code. Up to 8 phones on one Wi-Fi also work without the internet. If your connection drops, a bot drives your car until you are back.

**Gamepads.** Any button can be remapped, with a picture of the pad and a calibration screen. Two players can race on one phone: touch for player 1, a gamepad for player 2.

**Settings.** Presets from Very low to Ultra, and each effect can be turned on or off on its own. Auto resolution lowers the resolution after a race that ran slow. There are cheats (endless power-ups, super speed, fast stunts), and the menus are in English or Indonesian.

**Setup.** Choose your own `.bin`, `.iso` or `.chd` on screen, then compress it to about 310 MB or keep it plain for a faster setup. The APK is about 13 MB.

**Bug reports.** Optional and off by default. A report sends a picture and a log ([what they contain](PRIVACY.md)). Most fixes in this project came from them.

## Quick start

1. Download the APK from [Releases](../../releases/latest) and install it.
2. Open it once and allow **All files access**. The game keeps its files in the `RumbleRacing` folder of your phone's storage.
3. Put your own `.bin` or `.iso` in `RumbleRacing` or `Download`, then choose it on the game's screen.
4. Choose **Compress** (about 310 MB, a few minutes) or **Plain** (about 520 MB, faster). Afterwards the disc image can be deleted.

**Requirements:** Android 10 or newer (8 and 9 can install it, not tested yet), a 64-bit ARM phone with Vulkan, and about 1 GB free during setup. More in [PLAYING](docs/PLAYING.md).

## Tested phones

From bug reports sent by testers (races only, frames per second; the target is 60 unless the player chose 90 or 120):

| Phone | GPU | Reports | Median fps | Frames at 55+ |
|---|---|---|---|---|
| Infinix X6837 | ? | 1 | 120 | 100% |
| motorola moto g57 power | Adreno 710 | 3 | 118 | 68% |
| itel A666LN | Mali-G57 | 2 | 103 | 93% |
| ZTE Z2352N | Mali-G57 | 1 | 80 | 100% |
| vivo V2109 | Mali-G52 MC2 | 1 | 61 | 96% |
| OPPO CPH1823 | Mali-G72 MP3 | 2 | 60 | 89% |
| Infinix X6871 | Mali-G610 MC6 | 2 | 60 | 100% |
| Xiaomi M2007J20CG | Adreno 618 | 1 | 60 | 99% |
| OPPO CPH2591 | Mali-G52 MC2 | 1 | 60 | 100% |
| Xiaomi 23124RA7EO | Adreno 610 | 4 | 60 | 84% |
| vivo V2111 | PowerVR GE8320 | 3 | 60 | 98% |
| Xiaomi 23116PN5BC | Adreno 710 | 4 | 60 | 100% |
| Samsung SM-A075F | Mali-G57 MC2 | 1 | 60 | 100% |
| OPPO CPH2641 | Adreno 610 | 2 | 59 | 100% |

**Known issues:** some PowerVR phones (OPPO with GE8320) can still stop or run out of memory; Xclipse (Samsung Exynos) is untested; 2 Players was tested with a simulated player 2 only. Each version's tested and untested parts are in the [CHANGELOG](CHANGELOG.md).

## By the numbers

**All of the game's main program runs as native code.** None of the main CPU's code is emulated or interpreted. The vector units' small programs are native too; an interpreter checks them on their first runs and steps in for one it does not know. The same translated program is built for ARM64 (Android) and x86-64 (the PC build we test on).

| The game's program | |
|---|---|
| Functions | 2,312 (852 KB of MIPS code) |
| Translated to C++ and compiled native | 2,023 (88%) |
| Replaced by our own runtime code (PS2 libraries: kernel, graphics, video, pad, disc, memory card) | 125 (5%) |
| Left out: library functions nothing calls, or pieces compiled with the function before them | 164 (7%) |
| Interpreted at run time | 0 |
| Game functions patched or rewritten by hand | about 53 |
| Vector unit programs | native NEON code, by hand or by generators |
| Functions understood and named so far | 146 |

Where the code is, by part of the game (names are ours; the game ships without symbols):

| Part | Functions | Size | Share |
|---|---:|---:|---:|
| Game code not sorted yet (A) | 418 | 232,532 B | 26.7% |
| Game code not sorted yet (B) | 221 | 109,704 B | 12.6% |
| Front end and menus | 88 | 102,480 B | 11.7% |
| Rendering | 265 | 101,664 B | 11.7% |
| C library and math | 133 | 45,596 B | 5.2% |
| Loading and movies | 27 | 34,916 B | 4.0% |
| HUD and results | 48 | 29,252 B | 3.4% |
| MPEG video (IPU) | 128 | 28,428 B | 3.3% |
| Kernel and IOP link | 275 | 21,620 B | 2.5% |
| Other game code (resources, audio, saves, ...) | 560 | 126,804 B | 14.5% |
| Other PS2 libraries (memory card, disc, graphics, pad) | 149 | 39,504 B | 4.5% |

Memory of the PS2's main CPU (32 MB), read from the program and its start-up code:

| Start | End | Contents |
|---|---|---|
| `0x00100000` | `0x001D7BB8` | Code (entry `0x00100008`, main `0x00121620`) |
| `0x001D7BB8` | `0x001EEF80` | Data and constants (GP `0x001F16F0`) |
| `0x001EEF80` | `0x0024B010` | Zeroed data |
| `0x0024B010` | top | Heap, then a 64 KB stack |

A few addresses found while porting, each checked in the running game:

| Address | Meaning |
|---|---|
| `0x1F2280` | The racers, 8 pointers (count at `0x1F2270`) |
| `0x1F22B8` | Race clock, 1200 ticks per second |
| `0x1F22B4` | Race step per frame (20 = 1/60 s) |
| `0x1F2170` | Starting grid, 8 entries |
| `0x228875` | Difficulty: 0 Forgiving, 1 Intense, 2 No Mercy |
| `0x2288B0` | Track and its variant |
| racer + `0x134` | Power-ups held |

## How it works

The PS2's MIPS program is translated to C++ ahead of time and compiled for ARM64, then runs on a small PS2 runtime: the Emotion Engine's threads and system calls, the vector units, and a Graphics Synthesizer drawn with Vulkan. Touch controls, menus and settings are written for the phone around the game's own code. The full story, with the numbers and the mistakes, is in the documentation:

| | |
|---|---|
| [PLAYING](docs/PLAYING.md) | Install, set up, control, report problems |
| [HOW_IT_WORKS](docs/HOW_IT_WORKS.md) | From PS2 program to Android app |
| [JOURNAL](docs/JOURNAL.md) | The road from a black window to 60 fps |
| [REVERSE_ENGINEERING](docs/REVERSE_ENGINEERING.md) | Methods, and what we know of the game's code and memory |
| [ASSET_FORMATS](docs/ASSET_FORMATS.md) | The disc's files |
| [STATUS](docs/STATUS.md) | Which PS2 libraries and hardware are replaced, function by function |
| [BUILDING](docs/BUILDING.md) | What is in this repository and how it is built |
| [CONTRIBUTING](CONTRIBUTING.md) | How to help |

## Credits

Port by **PotatoRecomp / Yanpei (Cholifbima)**. Much of the work was done with an AI assistant (Claude). Thank you to every tester who sent a report.

**Built on**

| Project | By | What we took |
|---|---|---|
| [PS2Recomp](https://github.com/ran-j/PS2Recomp) | ran-j and contributors | The recompiler and runtime that turn the PS2 program into C++ |
| [PS2RecompAIWorkflow](https://github.com/Ehren1337/PS2RecompAIWorkflow) | Ehren1337 | The Rumble Racing PC port on PS2Recomp: its game patches and Ghidra scripts were our starting point |

**Reverse engineering we learned from** (read for knowledge, no code taken)

| Project | By | What it taught us |
|---|---|---|
| [rumble-racing-re](https://github.com/mattbruv/rumble-racing-re) and [write-up](https://mattbruv.github.io/rumble-racing-re/) | mattbruv | Disc file formats: textures and models |
| [rumble-racing-ps2-decomp](https://github.com/ChrisCoy/rumble-racing-ps2-decomp) | ChrisCoy | Decompilation of the same USA program, with function names |
| [Rumble-Racing-PS-2-Modding](https://github.com/RenoAlFareza/Rumble-Racing-PS-2-Modding) | RenoAlFareza | Format notes from modding the PAL release |
| [downhill-revived](https://github.com/skuza-oss/downhill-revived) | skuza-oss | Notes on PS2 graphics on phone GPUs |

Libraries and licenses: [NOTICE](NOTICE.md).

If you enjoy it: [support on Sociabuzz](https://sociabuzz.com/cholif28). The port is free: if someone sold it to you, that is misuse.

## License

The code here is [GPL-3.0](LICENSE), like PS2Recomp. That covers our code only, not the game.

---

## Bahasa Indonesia

Port Android native **Rumble Racing** (PS2, versi USA) buatan penggemar. Bukan emulator dan bukan produk resmi EA. **Data game tidak disertakan:** pakai salinan game milikmu sendiri. Kami tidak mendukung pembajakan.

Video, gambar dan angka lengkap ada di bagian atas (bahasa Inggris). Dari fungsi pustaka PS2 yang dipakai game, **56% sudah diganti kode kami sendiri**; sisanya kode asli yang dikompilasi untuk HP, tanpa emulasi ([rincian](docs/STATUS.md)).

**Fitur utama:** semua trek dan mobil, 60 fps di kebanyakan HP (90/120 fps kalau layarnya mendukung), layar lebar, **kontrol layar sentuh penuh** dengan editor tata letak, setir gyro, gamepad, **Mabar** 2 pemain di satu HP, cheat, setelan grafis dari paling ringan sampai Ultra, resolusi otomatis, dan bahasa Indonesia.

1. Pasang APK dari halaman [Releases](../../releases/latest), lalu buka sekali.
2. Izinkan "Akses semua file" saat diminta. Game menyimpan filenya di folder `RumbleRacing` di penyimpanan internal.
3. Taruh file `.bin`, `.iso` atau `.chd` game milikmu di folder `RumbleRacing` atau `Download`, lalu pilih di layar game.
4. Pilih **Kompres** (sekitar 310 MB, beberapa menit) atau **Biasa** (sekitar 520 MB, lebih cepat). Setelah selesai, file disk boleh dihapus.

Menemukan bug? Nyalakan **Laporan bug** di Pengaturan, lalu tekan ikon kecil di atas layar. Selama menyala, crash dan force close juga dilaporkan otomatis.

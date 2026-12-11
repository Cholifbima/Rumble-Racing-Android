# Rumble Racing for Android

A fan-made native Android port of **Rumble Racing** (PlayStation 2, 2001, USA release SLUS-20174), made by static recompilation. It is not an emulator: the game's own program is translated to C++ ahead of time, compiled for ARM64, and run on a small PS2 runtime with a Vulkan renderer.

**Status: 0.6.** [Download](../../releases) · [How to play](docs/PLAYING.md) · [Bahasa Indonesia](#bahasa-indonesia)

> This project contains no game data. You need your own copy of the game. It is not affiliated with or endorsed by Electronic Arts. Rumble Racing and its content belong to their owners.

## What works

- Every track, at about 60 fps on most tested phones (see the table below), 90/120 fps where the screen allows
- Widescreen races and menus, and higher resolution than the PS2
- Touch controls with a layout editor, tilt (gyro) steering, and gamepads with remappable buttons
- Autosave, save slots, and import of PS2 saves
- English and Indonesian
- 2 Players on one phone: touch for player 1, a gamepad for player 2
- Auto resolution, and a check for new versions on GitHub (both can be turned off)
- Optional bug reports, off by default ([what they contain](PRIVACY.md))

## What does not, or is untested

- 2 Players with a real gamepad (tested with a simulated player 2 only); Online play
- Some PowerVR phones (OPPO with GE8320) still stop or run out of memory; Xclipse (Samsung Exynos) is untested
- Mods: the Mod Loader is planned
- See [CHANGELOG](CHANGELOG.md) for what was and was not tested in each version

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

## Plans

Online play, a Mod Loader for cars, tracks and looks, and more phones. Ideas and reports are welcome in [Issues](../../issues).

## Requirements

Android 10 or newer, a 64-bit ARM phone with Vulkan, about 1 GB free during setup, and an image (`.bin` or `.iso`) of your own USA disc.

## Documentation

| | |
|---|---|
| [PLAYING](docs/PLAYING.md) | Install, set up, control, report problems |
| [HOW_IT_WORKS](docs/HOW_IT_WORKS.md) | From PS2 program to Android app |
| [JOURNAL](docs/JOURNAL.md) | The road from a black window to 60 fps, with the numbers and the mistakes |
| [REVERSE_ENGINEERING](docs/REVERSE_ENGINEERING.md) | Methods, and what we know of the game's code and memory |
| [ASSET_FORMATS](docs/ASSET_FORMATS.md) | The disc's files |
| [BUILDING](docs/BUILDING.md) | What is in this repository and how it is built |
| [CONTRIBUTING](CONTRIBUTING.md) | How to help |

## Credits

Port by **PotatoRecomp / Yanpei (Cholifbima)**. It stands on [PS2Recomp](https://github.com/ran-j/PS2Recomp) and [PS2RecompAIWorkflow](https://github.com/Ehren1337/PS2RecompAIWorkflow). All credits: [NOTICE](NOTICE.md). Much of the work was done with an AI assistant (Claude).

If you enjoy it: [support on Sociabuzz](https://sociabuzz.com/cholif28).

## License

The code here is [GPL-3.0](LICENSE), like PS2Recomp. That covers our code only, not the game.

## Bahasa Indonesia

Port Android native Rumble Racing (PS2, versi USA) buatan penggemar, bukan emulator dan bukan produk resmi EA. **Data game tidak disertakan:** pakai salinan game milikmu sendiri. Kami tidak mendukung pembajakan.

1. Pasang APK dari halaman [Releases](../../releases), lalu buka sekali.
2. Izinkan "Akses semua file" saat diminta. Game menyimpan filenya di folder `RumbleRacing` di penyimpanan internal, supaya bisa kamu lihat.
3. Taruh file `.bin` atau `.iso` game milikmu di folder `RumbleRacing` atau `Download`, lalu pilih di layar game.
4. Pilih **Kompres** (sekitar 310 MB, beberapa menit) atau **Biasa** (sekitar 520 MB, lebih cepat). Setelah selesai, file disk boleh dihapus.

Baru di 0.6: menu **Mabar** (2 pemain di satu HP: sentuh = pemain 1, gamepad = pemain 2), **Resolusi otomatis**, dan **Cek versi baru** yang memberi tahu di menu utama bila ada rilis baru di GitHub.

Menemukan bug? Nyalakan **Laporan bug** di Pengaturan, lalu tekan ikon kecil di atas layar. Selama menyala, crash dan force close juga dilaporkan otomatis.

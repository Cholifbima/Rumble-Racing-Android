# Rumble Racing for Android

A fan-made native Android port of **Rumble Racing** (PlayStation 2, 2001, USA release SLUS-20174), made by static recompilation. It is not an emulator: the game's own program is translated to C++ ahead of time, compiled for ARM64, and run on a small PS2 runtime with a Vulkan renderer.

**Status: 0.3, open test.** [Download](../../releases) · [How to play](docs/PLAYING.md) · [Bahasa Indonesia](#bahasa-indonesia)

> This project contains no game data. You need your own copy of the game. It is not affiliated with or endorsed by Electronic Arts. Rumble Racing and its content belong to their owners.

## What works

- Every track, at about 60 fps on the development phone (Snapdragon with Adreno 710)
- Widescreen races and menus, and higher resolution than the PS2
- Touch controls with a layout editor, tilt (gyro) steering, and gamepads with remappable buttons
- Autosave, save slots, and import of PS2 saves
- English and Indonesian
- Optional bug reports, off by default ([what they contain](PRIVACY.md))

## What does not, or is untested

- Two players and the intro movies
- Phones with Mali, PowerVR or Xclipse graphics: never tried. Reports are welcome.
- See [CHANGELOG](CHANGELOG.md) for what was and was not tested in each version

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

Menemukan bug? Nyalakan **Laporan bug** di Pengaturan, lalu tekan ikon kecil di atas layar. Selama menyala, crash dan force close juga dilaporkan otomatis.

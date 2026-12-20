# Notice

Rumble Racing is a game by Electronic Arts (2001). This project is not affiliated with or endorsed by EA or Sony. All trademarks belong to their owners. No disc data or translated game source is included in this repository.

## Code

| Project | Use | License |
|---|---|---|
| [PS2Recomp](https://github.com/ran-j/PS2Recomp), ran-j and contributors | Recompiler and runtime; `engine/` is derived from it | GPL-3.0 |
| [PS2RecompAIWorkflow](https://github.com/Ehren1337/PS2RecompAIWorkflow), Ehren1337 | Rumble Racing patches; part of `engine/` | GPL-3.0 |
| [raylib](https://github.com/raysan5/raylib) | Window, input, sound output | zlib |
| [Diligent Core](https://github.com/DiligentGraphics/DiligentCore) | Vulkan | Apache-2.0 |
| [Abseil](https://github.com/abseil/abseil-cpp) | Library | Apache-2.0 |
| [libchdr](https://github.com/rtissera/libchdr), Romain Tisserand and contributors | Reading .chd disc images; `engine/ps2xRuntime/third_party/libchdr` (license text there) | BSD-3-Clause |
| [miniz](https://github.com/richgel999/miniz), [zstd](https://github.com/facebook/zstd), [dr_flac](https://github.com/mackron/dr_libs), LZMA decoder | Decoders used by libchdr, in its `deps/` | MIT, BSD-3-Clause, Public domain / MIT-0, Public domain |
| [LZMA SDK](https://www.7-zip.org/sdk.html) 26.06, Igor Pavlov | LZMA encoder for packing a disc image on the phone; `engine/ps2xRuntime/third_party/lzma` | Public domain |

## Research we learned from

[mattbruv](https://mattbruv.github.io/rumble-racing-re/) (formats), [RenoAlFareza](https://github.com/RenoAlFareza/Rumble-Racing-PS-2-Modding) (formats), [ChrisCoy](https://github.com/ChrisCoy/rumble-racing-ps2-decomp) (decompilation), and the notes of [downhill-revived](https://github.com/skuza-oss/downhill-revived) on phone graphics. No code was taken from them.

Files in `engine/` were changed for this port in December 2026.

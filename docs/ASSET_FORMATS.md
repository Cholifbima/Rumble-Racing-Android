# Asset formats

**[V]** verified on the USA disc, **[R]** from other people's research, not verified by us.

## Chunks [V]

`tag[4]` with its letters reversed, then `u32` size, little endian, including these 8 bytes. Files are laid out on a 0x6000 byte grid. Where only 4 bytes remain before the next line, the filler is `FILL` or `PADD` without a size.

| File | Chunks |
|---|---|
| `.TRK`, `GLBLDATA.PS2` | CTRL, SHOC, SWVR, FILL; `FE2.TRK` also VAGM |
| `.AV`, `.AV2` | SWVR, VAGB, VAGM, PADD, FILL |
| `.FLM` | MPG2, VAGM, FILL |

SHOC holds resources: a sub-tag at +16 is SHDR (header; resource type at +24), SDAT (plain data) or Rdat (compressed).

RLst names the resources: `u32` count, then entries of 32 bytes: reversed type, `u32` index, 24 byte name. Long names lose their beginning.

## Rdat compression [V]

A `u32` size of the result, then commands that start with two bytes `a b`:

- `(a & 0x88) == 0x88`, `k = a >> 4 & 7`. For `k = 0` copy `(a & 7) << 8 | b` literal bytes. Otherwise repeat the byte found `k | (a & 7) << 3` back, `b + 3` times.
- Otherwise copy `(a >> 4 & 7) + 3` bytes from `(a & 15) << 8 | b` back. A count field of 7 adds the next byte. With `a & 0x80` start two bytes later and copy backwards.

## Resource types

| Type | Entries | Content |
|---|---:|---|
| Cact | 3123 | Actors |
| o3d, o3da | 545 | Models, animated models |
| txf | 240 | Textures |
| CarI, Bimg, Timg, Cimg, Gimg | 165 | IPU pictures |
| Cnet | 45 | Paths |
| obf | 32 | Track meshes |
| Cshd, Cvkh, Cvkb | 54 | Sound banks |
| Ceng | 12 | Engine sounds |
| sfn, TxtR | 11 | Fonts, texts |
| Csac, gmd | 67 | Unknown |

TXF [R]: sub-chunks HEAD, ZTHE, CLHE, TXDA, CLDA. PSMT8 is 19, PSMT4 is 20; PSMT8 palettes are shuffled 8x2.

## LSC, loading pictures [V in part]

`ipum`, `u32` size, `u16` width (512), `u16` height (448), `u32` frames, then IPU data.

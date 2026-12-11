"""Unpack a GS capture from a Visual bug report (web: "Unduh rekaman GS", report-N.rrcap) for the PC replay.

    python -I tools/gscap.py report-120.rrcap [out.gscap]

Then replay it (toolchain/b-run/ps2xRuntime):
    PS2_GS_GPU=vulkan PS2_GS_HW=1 PS2_GS_REPLAY=out.gscap PS2_GS_REPLAY_OUT=out.ppm ps2EntryRunner.exe
If the PC picture is wrong too, the phone's data was wrong; if it is right, the phone's GPU drew it wrong.
"""
import lzma
import struct
import sys


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    src = sys.argv[1]
    dst = sys.argv[2] if len(sys.argv) > 2 else src.rsplit('.', 1)[0] + '.gscap'
    with open(src, 'rb') as f:
        packed = f.read()
    raw = lzma.decompress(packed, format=lzma.FORMAT_ALONE)
    with open(dst, 'wb') as f:
        f.write(raw)
    # A short summary: kinds of records (0 VRAM, 1 draws, 2/3 uploads, 7 presents).
    counts, at = {}, 0
    while at + 8 <= len(raw):
        kind, size = struct.unpack_from('<II', raw, at)
        counts[kind] = counts.get(kind, 0) + 1
        at += 8 + size
    print(f'{dst}: {len(raw)} bytes, records {dict(sorted(counts.items()))}')
    return 0


if __name__ == '__main__':
    sys.exit(main())

"""Read the native crash of an automatic report (field crash_b64, Android's protobuf tombstone) and name our frames.

    python -I tools/tomb.py report.json            # the report's JSON (wrangler: select data from reports where id=N)
    python -I tools/tomb.py tombstone.pb

Prints the signal, the crashing thread and every thread with frames in libps2EntryRunner.so; those frames go through
llvm-addr2line with the unstripped lib (toolchain/b-android/ps2xRuntime/libps2EntryRunner.so), which must be the same
build as the report (compare the build id printed).
"""
import base64
import json
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LIB = os.path.join(ROOT, 'toolchain', 'b-android', 'ps2xRuntime', 'libps2EntryRunner.so')
ADDR2LINE = 'D:/AndroidSDK/SDK/ndk/28.2.13676358/toolchains/llvm/prebuilt/windows-x86_64/bin/llvm-addr2line.exe'


def fields(b):
    """protobuf wire format -> list of (field, value); value is int or bytes."""
    out, i = [], 0
    while i < len(b):
        key, i = varint(b, i)
        f, t = key >> 3, key & 7
        if t == 0:
            v, i = varint(b, i)
        elif t == 1:
            v, i = int.from_bytes(b[i:i + 8], 'little'), i + 8
        elif t == 2:
            n, i = varint(b, i)
            v, i = b[i:i + n], i + n
        elif t == 5:
            v, i = int.from_bytes(b[i:i + 4], 'little'), i + 4
        else:
            raise ValueError(f'wire type {t}')
        out.append((f, v))
    return out


def varint(b, i):
    n = s = 0
    while True:
        c = b[i]
        i += 1
        n |= (c & 127) << s
        s += 7
        if c < 128:
            return n, i


def text(v):
    return v.decode('utf-8', 'replace') if isinstance(v, bytes) else str(v)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    raw = open(sys.argv[1], 'rb').read()
    if raw[:1] == b'{':
        raw = base64.b64decode(json.loads(raw)['crash_b64'])
    top = fields(raw)
    tid = next((v for f, v in top if f == 6), None)
    for f, v in top:
        if f == 10:  # signal
            s = dict(fields(v))
            print('signal', text(s.get(2, b'')), text(s.get(4, b'')), 'fault address', hex(s.get(9, 0)) if 9 in s else '')
        if f == 15:  # cause
            print('cause', text(dict(fields(v)).get(1, b'')))
    print('crashing thread', tid)
    threads = []
    for f, v in top:
        if f == 16:
            entry = dict(fields(v))
            threads.append(fields(entry[2]))
    want = []
    for t in threads:
        d = dict(t)
        frames = [dict(fields(v)) for f, v in t if f == 4]
        ours = any(b'libps2EntryRunner' in fr.get(6, b'') for fr in frames)
        if d.get(1) != tid and not ours:
            continue
        print(f'\n== thread {d.get(1)} {text(d.get(2, b""))}{"  <- crashed" if d.get(1) == tid else ""}')
        for k, fr in enumerate(frames):
            lib = text(fr.get(6, b'')).split('!')[-1].split('/')[-1]
            pc = fr.get(1, 0)
            name = text(fr.get(4, b''))
            print(f'  #{k:02d} {lib:28} {pc:#10x} {name}')
            if lib == 'libps2EntryRunner.so':
                want.append(pc)
                if k == 0 or not name:
                    print('      build id', text(fr.get(8, b'')))
    if want and os.path.exists(LIB) and os.path.exists(ADDR2LINE):
        print('\n== our frames')
        r = subprocess.run([ADDR2LINE, '-f', '-C', '-e', LIB] + [hex(p) for p in want], capture_output=True, text=True)
        lines = r.stdout.splitlines()
        for k, pc in enumerate(want):
            print(f'  {pc:#10x} {lines[2 * k] if 2 * k < len(lines) else "?"}  {lines[2 * k + 1] if 2 * k + 1 < len(lines) else ""}')
    return 0


if __name__ == '__main__':
    sys.exit(main())

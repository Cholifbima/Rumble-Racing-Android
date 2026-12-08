"""Losslessly compress game data files for the phone. usage: python -I tools/rrpack.py SRC_DIR OUT_DIR
Each packed file keeps its name; the game's rr_pack.cpp reads it transparently. Plain files keep working, so any
file can be replaced by an unpacked (modded) one. Every block is decompressed and compared before it is accepted."""
import os, sys, struct, lzma, hashlib, shutil
from concurrent.futures import ProcessPoolExecutor
CH, PER = 65536, 16
def best(raw):
    out, props = raw, 0xffffffff
    for lc, lp, pb in ((3, 0, 2), (0, 4, 4), (0, 2, 2)):
        f = [{'id': lzma.FILTER_LZMA1, 'preset': 9 | lzma.PRESET_EXTREME, 'dict_size': 1 << 20, 'lc': lc, 'lp': lp, 'pb': pb}]
        z = lzma.compress(raw, lzma.FORMAT_RAW, filters=f)
        if len(z) < min(len(out), len(raw) * .97):
            assert lzma.decompress(z, lzma.FORMAT_RAW, filters=f) == raw
            out, props = z, lc | lp << 8 | pb << 16
    return out, props
def chunks(p):
    with open(p, 'rb') as f:
        while b := f.read(CH): yield b
def main(src, out):
    total = done = 0
    with ProcessPoolExecutor(6) as pool:
        for d, ds, fs in os.walk(src):
            ds.sort()
            for f in sorted(fs):
                p = os.path.join(d, f); o = os.path.join(out, os.path.relpath(p, src)); n = os.path.getsize(p); os.makedirs(os.path.dirname(o), exist_ok=True); total += n
                if n < 1 << 20 or f.upper().startswith('SLUS'): shutil.copyfile(p, o); done += n; continue
                base, known = '', {}
                if f.upper().endswith('.AV2') and os.path.exists(p[:-1]):
                    base = f[:-1]
                    for i, b in enumerate(chunks(p[:-1])):
                        if len(b) == CH: known.setdefault(hashlib.sha1(b).digest(), 0x80000000 | i)
                table, unique = [], []
                for b in chunks(p):
                    b = b.ljust(CH, b'\0'); k = hashlib.sha1(b).digest()
                    if k not in known: known[k] = len(unique); unique.append(b)
                    table.append(known[k])
                blocks = list(pool.map(best, [b''.join(unique[i:i + PER]) for i in range(0, len(unique), PER)]))
                head = b'RRPK1\0\0\0' + struct.pack('<QIIII', n, len(table), len(unique), len(blocks), len(base)) + base.encode() + struct.pack('<%dI' % len(table), *table)
                at = len(head) + 16 * len(blocks); rows = b''
                for z, props in blocks: rows += struct.pack('<QII', at, len(z), props); at += len(z)
                if at > n * .97: shutil.copyfile(p, o); done += n; print('%-12s plain' % f, flush=True); continue
                with open(o, 'wb') as h: h.write(head + rows); [h.write(z) for z, _ in blocks]
                done += at; print('%-12s %6.1f -> %6.1f MB%s' % (f, n / 1e6, at / 1e6, '  shares ' + base if base else ''), flush=True)
    print('TOTAL %.1f -> %.1f MB' % (total / 1e6, done / 1e6))
if __name__ == '__main__': main(*sys.argv[1:3])
